    { "cast abstract",
      R"text(Entry #1 #2 #8
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B L1
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrW vg6:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg7:d [vg4,-,s1,x0,f0,c-,16]
UbfmX vg8:d vg1:u #0 #7
MoveConstant vg10:d #17 #1
LsrvW vg9:d vg10:u vg8:u
AndImmediateW vg11:d vg9:u #1
UbfmX vg12:d vg1:u #0 #7
MoveConstant vg14:d #32 #1
LsrvW vg13:d vg14:u vg12:u
AndImmediateW vg15:d vg13:u #1
AddW vg16:d vg11:u vg15:u
UbfmX vg17:d vg1:u #0 #7
MoveConstant vg19:d #64 #1
LsrvW vg18:d vg19:u vg17:u
AndImmediateW vg20:d vg18:u #1
UbfmX vg21:d vg1:u #0 #7
MoveConstant vg23:d #113 #1
LsrvW vg22:d vg23:u vg21:u
AndImmediateW vg24:d vg22:u #1
AddW vg25:d vg20:u vg24:u
AddW vg26:d vg16:u vg25:u
UbfmX vg27:d vg1:u #0 #7
MoveConstant vg29:d #0 #1
LsrvW vg28:d vg29:u vg27:u
AndImmediateW vg30:d vg28:u #1
UbfmX vg31:d vg2:u #0 #7
MoveConstant vg33:d #127 #1
LsrvW vg32:d vg33:u vg31:u
AndImmediateW vg34:d vg32:u #1
AddW vg35:d vg30:u vg34:u
UbfmX vg36:d vg2:u #0 #7
MoveConstant vg38:d #0 #1
LsrvW vg37:d vg38:u vg36:u
AndImmediateW vg39:d vg37:u #1
UbfmX vg40:d vg3:u #0 #7
MoveConstant vg42:d #1 #1
LsrvW vg41:d vg42:u vg40:u
AndImmediateW vg43:d vg41:u #1
AddW vg44:d vg39:u vg43:u
AddW vg45:d vg35:u vg44:u
AddW vg46:d vg26:u vg45:u
Return vg46:u #0 #0 #0
)text" },
    { "cast struct guarded",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
LdrX vg32:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg33:d [vg32,-,s1,x0,f0,c-,0]
UbfmX vg34:d vg1:u #0 #7
AddImmediateX vg35:d vg2:u #48 #0
SubImmediateW vg36:d vg34:u #4 #0
UbfmX vg37:d vg1:u #32 #63
SubW vg38:d vg37:u vg4:u
AddImmediateX vg39:d vg38:u #8 #0
AddExtendedX vg40:d vg3:u vg37:u #2
SubsImmediateW pg32:d vg36:u #1 #0
CselX vg41:d vg40:u vg35:u #9
CselX vg42:d vg39:u pg32:u #9
SubsX pg32:d vg42:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg36:u #1 #0
CsincW vg43:d pg32:u pg32:u #8
LdrW vg44:d [vg41,-,s1,x0,f0,c-,0]
LdrX vg45:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg46:d vg45:u vg44:u #0 #4
LdrW vg47:d [vg46,-,s1,x0,f0,c-,8]
LdrX vg48:d [vg46,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg47:u #0 #0
CsincW vg49:d pg32:u pg32:u #3
MoveConstant vg50:d #0 #1
CselX vg51:d vg50:u pg32:u #2
LdrWRegister vg52:d [vg48,vg51,s4,x0,f0,c-,0]
SubsW pg32:d vg52:u vg33:u
CsincW vg53:d pg32:u pg32:u #1
AndW vg54:d vg49:u vg53:u
AndW vg55:d vg54:u vg43:u
AddW vg56:d vg31:u vg55:u
Return vg56:u #0 #0 #0
)text" },
    { "cast struct unguarded",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
LdrX vg32:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg33:d [vg32,-,s1,x0,f0,c-,0]
UbfmX vg34:d vg1:u #0 #7
AddImmediateX vg35:d vg2:u #48 #0
SubImmediateW vg36:d vg34:u #4 #0
UbfmX vg37:d vg1:u #32 #63
SubW vg38:d vg37:u vg4:u
AddImmediateX vg39:d vg38:u #8 #0
AddExtendedX vg40:d vg3:u vg37:u #2
SubsImmediateW pg32:d vg36:u #1 #0
CselX vg41:d vg40:u vg35:u #9
CselX vg42:d vg39:u pg32:u #9
SubsX pg32:d vg42:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg36:u #1 #0
CsincW vg43:d pg32:u pg32:u #8
LdrW vg44:d [vg41,-,s1,x0,f0,c-,0]
LdrX vg45:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg46:d vg45:u vg44:u #0 #4
LdrW vg47:d [vg46,-,s1,x0,f0,c-,8]
LdrX vg48:d [vg46,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg47:u #0 #0
CsincW vg49:d pg32:u pg32:u #3
MoveConstant vg50:d #0 #1
CselX vg51:d vg50:u pg32:u #2
LdrWRegister vg52:d [vg48,vg51,s4,x0,f0,c-,0]
SubsW pg32:d vg52:u vg33:u
CsincW vg53:d pg32:u pg32:u #1
AndW vg54:d vg49:u vg53:u
AndW vg55:d vg54:u vg43:u
AddW vg56:d vg31:u vg55:u
Return vg56:u #0 #0 #0
)text" },
    { "cast struct barrier",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
LdrX vg32:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg33:d [vg32,-,s1,x0,f0,c-,0]
UbfmX vg34:d vg1:u #0 #7
AddImmediateX vg35:d vg2:u #48 #0
SubImmediateW vg36:d vg34:u #4 #0
UbfmX vg37:d vg1:u #32 #63
SubW vg38:d vg37:u vg4:u
AddImmediateX vg39:d vg38:u #8 #0
AddExtendedX vg40:d vg3:u vg37:u #2
SubsImmediateW pg32:d vg36:u #1 #0
CselX vg41:d vg40:u vg35:u #9
CselX vg42:d vg39:u pg32:u #9
SubsX pg32:d vg42:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg36:u #1 #0
CsincW vg43:d pg32:u pg32:u #8
LdrW vg44:d [vg41,-,s1,x0,f0,c-,0]
LdrX vg45:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg46:d vg45:u vg44:u #0 #4
LdrW vg47:d [vg46,-,s1,x0,f0,c-,8]
LdrX vg48:d [vg46,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg47:u #0 #0
CsincW vg49:d pg32:u pg32:u #3
MoveConstant vg50:d #0 #1
CselX vg51:d vg50:u pg32:u #2
LdrWRegister vg52:d [vg48,vg51,s4,x0,f0,c-,0]
SubsW pg32:d vg52:u vg33:u
CsincW vg53:d pg32:u pg32:u #1
AndW vg54:d vg49:u vg53:u
AndW vg55:d vg54:u vg43:u
AddW vg56:d vg31:u vg55:u
Return vg56:u #0 #0 #0
)text" },
    { "cast deep",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,8]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #2 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #2 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
Return vg29:u #0 #0 #0
)text" },
    { "cast array",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
Return vg31:u #0 #0 #0
)text" },
    { "cast function guarded",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg10:d vg1:u #0 #7
AddImmediateX vg11:d vg2:u #48 #0
UbfmX vg12:d vg1:u #32 #63
AddShiftedX vg13:d vg8:u vg12:u #0 #5
SubsX pg32:d vg12:u vg9:u
CselX vg14:d vg13:u pg32:u #3
UbfmX vg15:d vg1:u #0 #7
SubsImmediateX pg32:d vg15:u #1 #0
CselX vg16:d vg14:u pg32:u #0
AddImmediateX vg17:d vg16:u #16 #0
SubsImmediateX pg32:d vg16:u #0 #0
CselX vg18:d vg17:u vg11:u #1
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg19:d pg32:u pg32:u #1
LdrW vg20:d [vg18,-,s1,x0,f0,c-,0]
LdrX vg21:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg22:d vg21:u vg20:u #0 #4
LdrW vg23:d [vg22,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg22,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg23:u #0 #0
CsincW vg25:d pg32:u pg32:u #3
MoveConstant vg26:d #0 #1
CselX vg27:d vg26:u pg32:u #2
LdrWRegister vg28:d [vg24,vg27,s4,x0,f0,c-,0]
SubsW pg32:d vg28:u vg7:u
CsincW vg29:d pg32:u pg32:u #1
AndW vg30:d vg25:u vg29:u
AndW vg31:d vg30:u vg19:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg32:d pg32:u pg32:u #1
OrrW vg33:d vg31:u vg32:u
LdrX vg34:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg35:d [vg34,-,s1,x0,f0,c-,0]
LdrX vg36:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg37:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg38:d vg1:u #0 #7
AddImmediateX vg39:d vg2:u #48 #0
UbfmX vg40:d vg1:u #32 #63
AddShiftedX vg41:d vg36:u vg40:u #0 #5
SubsX pg32:d vg40:u vg37:u
CselX vg42:d vg41:u pg32:u #3
UbfmX vg43:d vg1:u #0 #7
SubsImmediateX pg32:d vg43:u #1 #0
CselX vg44:d vg42:u pg32:u #0
AddImmediateX vg45:d vg44:u #16 #0
SubsImmediateX pg32:d vg44:u #0 #0
CselX vg46:d vg45:u vg39:u #1
SubsImmediateW pg32:d vg38:u #1 #0
CsincW vg47:d pg32:u pg32:u #1
LdrW vg48:d [vg46,-,s1,x0,f0,c-,0]
LdrX vg49:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg50:d vg49:u vg48:u #0 #4
LdrW vg51:d [vg50,-,s1,x0,f0,c-,8]
LdrX vg52:d [vg50,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg51:u #0 #0
CsincW vg53:d pg32:u pg32:u #3
MoveConstant vg54:d #0 #1
CselX vg55:d vg54:u pg32:u #2
LdrWRegister vg56:d [vg52,vg55,s4,x0,f0,c-,0]
SubsW pg32:d vg56:u vg35:u
CsincW vg57:d pg32:u pg32:u #1
AndW vg58:d vg53:u vg57:u
AndW vg59:d vg58:u vg47:u
AddW vg60:d vg33:u vg59:u
Return vg60:u #0 #0 #0
)text" },
    { "cast function unguarded",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
UbfmX vg9:d vg1:u #0 #7
AddImmediateX vg10:d vg2:u #48 #0
UbfmX vg11:d vg1:u #32 #63
AddShiftedX vg12:d vg8:u vg11:u #0 #5
UbfmX vg13:d vg1:u #0 #7
SubsImmediateX pg32:d vg13:u #1 #0
CselX vg14:d vg12:u pg32:u #0
AddImmediateX vg15:d vg14:u #16 #0
SubsImmediateX pg32:d vg14:u #0 #0
CselX vg16:d vg15:u vg10:u #1
SubsImmediateW pg32:d vg9:u #1 #0
CsincW vg17:d pg32:u pg32:u #1
LdrW vg18:d [vg16,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
LdrX vg32:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg33:d [vg32,-,s1,x0,f0,c-,0]
LdrX vg34:d [pg28,-,s1,x0,f0,c-,56]
UbfmX vg35:d vg1:u #0 #7
AddImmediateX vg36:d vg2:u #48 #0
UbfmX vg37:d vg1:u #32 #63
AddShiftedX vg38:d vg34:u vg37:u #0 #5
UbfmX vg39:d vg1:u #0 #7
SubsImmediateX pg32:d vg39:u #1 #0
CselX vg40:d vg38:u pg32:u #0
AddImmediateX vg41:d vg40:u #16 #0
SubsImmediateX pg32:d vg40:u #0 #0
CselX vg42:d vg41:u vg36:u #1
SubsImmediateW pg32:d vg35:u #1 #0
CsincW vg43:d pg32:u pg32:u #1
LdrW vg44:d [vg42,-,s1,x0,f0,c-,0]
LdrX vg45:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg46:d vg45:u vg44:u #0 #4
LdrW vg47:d [vg46,-,s1,x0,f0,c-,8]
LdrX vg48:d [vg46,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg47:u #0 #0
CsincW vg49:d pg32:u pg32:u #3
MoveConstant vg50:d #0 #1
CselX vg51:d vg50:u pg32:u #2
LdrWRegister vg52:d [vg48,vg51,s4,x0,f0,c-,0]
SubsW pg32:d vg52:u vg33:u
CsincW vg53:d pg32:u pg32:u #1
AndW vg54:d vg49:u vg53:u
AndW vg55:d vg54:u vg43:u
AddW vg56:d vg31:u vg55:u
Return vg56:u #0 #0 #0
)text" },
    { "cast function barrier",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg10:d vg1:u #0 #7
AddImmediateX vg11:d vg2:u #48 #0
UbfmX vg12:d vg1:u #32 #63
AddShiftedX vg13:d vg8:u vg12:u #0 #5
SubsX pg32:d vg12:u vg9:u
CselX vg14:d vg13:u pg32:u #3
Csdb
UbfmX vg15:d vg1:u #0 #7
SubsImmediateX pg32:d vg15:u #1 #0
CselX vg16:d vg14:u pg32:u #0
Csdb
AddImmediateX vg17:d vg16:u #16 #0
SubsImmediateX pg32:d vg16:u #0 #0
CselX vg18:d vg17:u vg11:u #1
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg19:d pg32:u pg32:u #1
LdrW vg20:d [vg18,-,s1,x0,f0,c-,0]
LdrX vg21:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg22:d vg21:u vg20:u #0 #4
LdrW vg23:d [vg22,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg22,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg23:u #0 #0
CsincW vg25:d pg32:u pg32:u #3
MoveConstant vg26:d #0 #1
CselX vg27:d vg26:u pg32:u #2
LdrWRegister vg28:d [vg24,vg27,s4,x0,f0,c-,0]
SubsW pg32:d vg28:u vg7:u
CsincW vg29:d pg32:u pg32:u #1
AndW vg30:d vg25:u vg29:u
AndW vg31:d vg30:u vg19:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg32:d pg32:u pg32:u #1
OrrW vg33:d vg31:u vg32:u
LdrX vg34:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg35:d [vg34,-,s1,x0,f0,c-,0]
LdrX vg36:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg37:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg38:d vg1:u #0 #7
AddImmediateX vg39:d vg2:u #48 #0
UbfmX vg40:d vg1:u #32 #63
AddShiftedX vg41:d vg36:u vg40:u #0 #5
SubsX pg32:d vg40:u vg37:u
CselX vg42:d vg41:u pg32:u #3
Csdb
UbfmX vg43:d vg1:u #0 #7
SubsImmediateX pg32:d vg43:u #1 #0
CselX vg44:d vg42:u pg32:u #0
Csdb
AddImmediateX vg45:d vg44:u #16 #0
SubsImmediateX pg32:d vg44:u #0 #0
CselX vg46:d vg45:u vg39:u #1
SubsImmediateW pg32:d vg38:u #1 #0
CsincW vg47:d pg32:u pg32:u #1
LdrW vg48:d [vg46,-,s1,x0,f0,c-,0]
LdrX vg49:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg50:d vg49:u vg48:u #0 #4
LdrW vg51:d [vg50,-,s1,x0,f0,c-,8]
LdrX vg52:d [vg50,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg51:u #0 #0
CsincW vg53:d pg32:u pg32:u #3
MoveConstant vg54:d #0 #1
CselX vg55:d vg54:u pg32:u #2
LdrWRegister vg56:d [vg52,vg55,s4,x0,f0,c-,0]
SubsW pg32:d vg56:u vg35:u
CsincW vg57:d pg32:u pg32:u #1
AndW vg58:d vg53:u vg57:u
AndW vg59:d vg58:u vg47:u
AddW vg60:d vg33:u vg59:u
Return vg60:u #0 #0 #0
)text" },
    { "cast of ref.cast",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
SubsImmediateW pg32:d vg31:u #0 #0
TrapIf #0 #22
Return vg1:u #0 #0 #0
)text" },
    { "cast of br_on_cast_fail",
      R"text(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
CbzW vg29:u L2
B L3
MoveConstant vg39:d #0 #0
Return vg39:u #0 #0 #0
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #24
LdrX vg30:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg31:d [vg30,-,s1,x0,f0,c-,0]
LdrW vg32:d [vg30,-,s1,x0,f0,c-,8]
LdrX vg33:d [vg30,-,s1,x0,f0,c-,16]
UbfmX vg34:d vg1:u #32 #63
SubW vg35:d vg34:u vg32:u
AddImmediateX vg36:d vg35:u #12 #0
SubsX pg32:d vg36:u vg33:u
TrapIf #8 #28
AddExtendedX vg37:d vg31:u vg34:u #2
LdurW vg38:d [vg37,-,s1,x0,f0,c-,8]
Return vg38:u #0 #0 #0
)text" },
    { "cast past the scaled reach",
      R"text(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
MoveConstant vg8:d #16396 #1
LdrWRegister vg7:d [vg6,vg8,s1,x0,f0,c-,0]
UbfmX vg9:d vg1:u #0 #7
AddImmediateX vg10:d vg2:u #48 #0
SubImmediateW vg11:d vg9:u #4 #0
UbfmX vg12:d vg1:u #32 #63
SubW vg13:d vg12:u vg4:u
AddImmediateX vg14:d vg13:u #8 #0
AddExtendedX vg15:d vg3:u vg12:u #2
SubsImmediateW pg32:d vg11:u #1 #0
CselX vg16:d vg15:u vg10:u #9
CselX vg17:d vg14:u pg32:u #9
SubsX pg32:d vg17:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg11:u #1 #0
CsincW vg18:d pg32:u pg32:u #8
LdrW vg19:d [vg16,-,s1,x0,f0,c-,0]
LdrX vg20:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg21:d vg20:u vg19:u #0 #4
LdrW vg22:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg23:d [vg21,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg22:u #0 #0
CsincW vg24:d pg32:u pg32:u #3
MoveConstant vg25:d #0 #1
CselX vg26:d vg25:u pg32:u #2
LdrWRegister vg27:d [vg23,vg26,s4,x0,f0,c-,0]
SubsW pg32:d vg27:u vg7:u
CsincW vg28:d pg32:u pg32:u #1
AndW vg29:d vg24:u vg28:u
AndW vg30:d vg29:u vg18:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg31:d pg32:u pg32:u #1
OrrW vg32:d vg30:u vg31:u
Return vg32:u #0 #0 #0
)text" },
