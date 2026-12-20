; sigsetjmp(buf, savemask): __jmp_buf is 12 words, so the saved flag and the
; signal mask of the generic part start after it.
.global sigsetjmp
.global __sigsetjmp
.type sigsetjmp, %function
.type __sigsetjmp, %function
sigsetjmp:
__sigsetjmp:
	BNE R2, R0, 1f
	LDIH R12, %hi(setjmp)
	LDIL R12, %lo(setjmp)
	JR R12
1:
	ADDI R28, R28, -16
	ST [R28 + 12], R31
	ST [R28 + 8], R21
	ST [R28 + 4], R1
	ST [R28 + 0], R2
	ADDI R21, R1, 0

	LDIH R12, %hi(setjmp)
	LDIL R12, %lo(setjmp)
	JALR R12

	ADDI R2, R1, 0
	ADDI R1, R21, 0
	LD R21, [R28 + 8]
	LD R31, [R28 + 12]
	ADDI R28, R28, 16

	LDIH R12, %hi(__sigsetjmp_tail)
	LDIL R12, %lo(__sigsetjmp_tail)
	JR R12
