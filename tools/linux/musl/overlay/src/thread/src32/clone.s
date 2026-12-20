; __clone(func, stack, flags, arg, ptid, tls, ctid)
;           R1,    R2,    R3,  R4,   R5,  R6,   R7
; syscall(SYS_clone, flags, stack, ptid, tls, ctid)
;               R8      R1,    R2,   R3,  R4,   R5

.global __clone
.type  __clone, %function
__clone:
	; Put func and arg on the new stack
	ADDI R9, R0, -16
	AND R2, R2, R9
	ADDI R2, R2, -16
	ST [R2 + 0], R1
	ST [R2 + 4], R4

	ADDI R1, R3, 0
	ADDI R3, R5, 0
	ADDI R4, R6, 0
	ADDI R5, R7, 0
	ADDI R8, R0, 220 ; SYS_clone
	SYSCALL 0

	BEQ R1, R0, 1f
	; Parent
	JR R31

	; Child
1:	LD R9, [R28 + 0]
	LD R1, [R28 + 4]
	JALR R9

	; Exit
	ADDI R8, R0, 93 ; SYS_exit
	SYSCALL 0
