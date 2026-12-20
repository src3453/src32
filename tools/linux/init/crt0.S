; The kernel starts a process with SP at argc and every other register 0.
        .text
        .globl  _start
_start:
        ADD     R1, R28, R0
        LDIH    R12, %hi(start_c)
        LDIL    R12, %lo(start_c)
        JALR    R12
