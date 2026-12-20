.global __unmapself
.type __unmapself, %function
__unmapself:
	ADDI R8, R0, 215 ; SYS_munmap
	SYSCALL 0
	ADDI R8, R0, 93  ; SYS_exit
	SYSCALL 0
