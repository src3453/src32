; __syscall_cp_asm(&cancel, nr, a, b, c, d, e, f)
;                     R1,   R2, R3 ...                R8
.global __cp_begin
.hidden __cp_begin
.global __cp_end
.hidden __cp_end
.global __cp_cancel
.hidden __cp_cancel
.hidden __cancel
.global __syscall_cp_asm
.hidden __syscall_cp_asm
.type __syscall_cp_asm, %function
__syscall_cp_asm:
__cp_begin:
	LD R9, [R1 + 0]
	BNE R9, R0, __cp_cancel

	ADDI R9, R2, 0
	ADDI R1, R3, 0
	ADDI R2, R4, 0
	ADDI R3, R5, 0
	ADDI R4, R6, 0
	ADDI R5, R7, 0
	ADDI R6, R8, 0
	ADDI R8, R9, 0
	SYSCALL 0
__cp_end:
	JR R31
__cp_cancel:
	LDIH R12, %hi(__cancel)
	LDIL R12, %lo(__cancel)
	JR R12
