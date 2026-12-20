.global __setjmp
.global _setjmp
.global setjmp
.type __setjmp, %function
.type _setjmp,  %function
.type setjmp,   %function
__setjmp:
_setjmp:
setjmp:
	ST [R1 + 0],  R21
	ST [R1 + 4],  R22
	ST [R1 + 8],  R23
	ST [R1 + 12], R24
	ST [R1 + 16], R25
	ST [R1 + 20], R26
	ST [R1 + 24], R27
	ST [R1 + 28], R28
	ST [R1 + 32], R29
	ST [R1 + 36], R31
	ADDI R1, R0, 0
	JR R31
