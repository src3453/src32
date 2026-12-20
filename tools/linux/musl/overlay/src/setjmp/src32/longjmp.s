.global __longjmp
.global _longjmp
.global longjmp
.type __longjmp, %function
.type _longjmp,  %function
.type longjmp,   %function
__longjmp:
_longjmp:
longjmp:
	LD R21, [R1 + 0]
	LD R22, [R1 + 4]
	LD R23, [R1 + 8]
	LD R24, [R1 + 12]
	LD R25, [R1 + 16]
	LD R26, [R1 + 20]
	LD R27, [R1 + 24]
	LD R28, [R1 + 28]
	LD R29, [R1 + 32]
	LD R31, [R1 + 36]
	; the value is 1 when 0 is given
	ADDI R1, R2, 0
	BNE R1, R0, 1f
	ADDI R1, R0, 1
1:	JR R31
