.global __set_thread_area
.type   __set_thread_area, %function
__set_thread_area:
	ADDI R30, R1, 0
	ADDI R1, R0, 0
	JR R31
