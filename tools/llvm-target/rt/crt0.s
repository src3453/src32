; Start of a freestanding SRC32 test program: set SP and call main.
        .section .text.start,"ax"
        .globl  _start
_start:
        LDIH    R28, 0x80            ; stack top = 0x00800000
        LDIL    R28, 0
        .weak   __tls_base            ; set by a linker script that has thread-local data
        LDIH    R30, %hi(__tls_base)          ; tp = the TLS block (0 without it)
        LDIL    R30, %lo(__tls_base)
        LDIH    R12, %hi(main)
        LDIL    R12, %lo(main)
        JALR    R12
        HALT
