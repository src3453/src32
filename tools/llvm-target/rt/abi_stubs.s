; Hand-written callers and callees that follow doc/spec_ABI.md section 4 to the
; letter, so that the compiler's calling convention is checked against the
; document and not against itself.

        .data
        .globl  probe_mem, stub_r1, stub_r2
probe_mem:  .space 64
stub_r1:    .long 0
stub_r2:    .long 0

        .text
; Stores the argument words: R1-R8 at probe_mem[0..7], and SP+0..SP+15 at
; probe_mem[8..11]. Returns R1 = 0xAA, R2 = 0xBB.
        .globl  probe_p1, probe_p2, probe_p3, probe_p4, probe_p5
probe_p1:
probe_p2:
probe_p3:
probe_p4:
probe_p5:
        LDIH    R12, %hi(probe_mem)
        LDIL    R12, %lo(probe_mem)
        ST      [R12 + 0], R1
        ST      [R12 + 4], R2
        ST      [R12 + 8], R3
        ST      [R12 + 12], R4
        ST      [R12 + 16], R5
        ST      [R12 + 20], R6
        ST      [R12 + 24], R7
        ST      [R12 + 28], R8
        LD      R11, [R28 + 0]
        ST      [R12 + 32], R11
        LD      R11, [R28 + 4]
        ST      [R12 + 36], R11
        LD      R11, [R28 + 8]
        ST      [R12 + 40], R11
        LD      R11, [R28 + 12]
        ST      [R12 + 44], R11
        ADDI    R1, R0, 0xAA
        ADDI    R2, R0, 0xBB
        JR      R31

; Common tail of the stubs: store R1 and R2, restore LR and return.
stub_done:
        LDIH    R12, %hi(stub_r1)
        LDIL    R12, %lo(stub_r1)
        ST      [R12 + 0], R1
        ST      [R12 + 4], R2
        LD      R31, [R28 + 0]
        ADDI    R28, R28, 16
        JR      R31

; long long f_mixed(int a, long long b, short c, unsigned char d)
        .globl  stub_mixed
stub_mixed:
        ADDI    R28, R28, -16
        ST      [R28 + 0], R31
        ADDI    R1, R0, -5
        LDIH    R3, 0x0001
        LDIL    R3, 0x0002
        LDIH    R4, 0x0003
        LDIL    R4, 0x0004
        ADDI    R5, R0, -3
        ADDI    R6, R0, 200
        LDIH    R12, %hi(f_mixed)
        LDIL    R12, %lo(f_mixed)
        JALR    R12
        LDIH    R12, %hi(stub_done)
        LDIL    R12, %lo(stub_done)
        JR      R12

; int f_stack(int a1 .. int a10): words 8 and 9 are at SP+0 and SP+4
        .globl  stub_stack
stub_stack:
        ADDI    R28, R28, -16        ; 8 for the outgoing words, 8 for LR (kept at 8)
        ST      [R28 + 8], R31
        ADDI    R1, R0, 1
        ADDI    R2, R0, 2
        ADDI    R3, R0, 3
        ADDI    R4, R0, 4
        ADDI    R5, R0, 5
        ADDI    R6, R0, 6
        ADDI    R7, R0, 7
        ADDI    R8, R0, 8
        ADDI    R9, R0, 9
        ST      [R28 + 0], R9
        ADDI    R9, R0, 10
        ST      [R28 + 4], R9
        LDIH    R12, %hi(f_stack)
        LDIL    R12, %lo(f_stack)
        JALR    R12
        LDIH    R12, %hi(stub_r1)
        LDIL    R12, %lo(stub_r1)
        ST      [R12 + 0], R1
        LD      R31, [R28 + 8]
        ADDI    R28, R28, 16
        JR      R31

; double f_dbl(int a, double b, int c): b is in R3 (high) and R4 (low), R2 is
; skipped, c is in R5. The result is a double in R1 (high) and R2 (low).
        .globl  stub_double
stub_double:
        ADDI    R28, R28, -16
        ST      [R28 + 0], R31
        ADDI    R1, R0, 3
        LDIH    R3, 0x4004           ; 2.5 = 0x4004000000000000
        LDIL    R3, 0x0000
        ADDI    R4, R0, 0
        ADDI    R5, R0, 4
        LDIH    R12, %hi(f_dbl)
        LDIL    R12, %lo(f_dbl)
        JALR    R12
        LDIH    R12, %hi(stub_done)
        LDIL    R12, %lo(stub_done)
        JR      R12

; struct S3 { char c[3]; } f_s3(struct S3 s): the argument is in R1, its three
; bytes in bit 31..8; the result is returned the same way.
        .globl  stub_s3
stub_s3:
        ADDI    R28, R28, -16
        ST      [R28 + 0], R31
        LDIH    R1, 0x0A0B           ; bytes 0x0A 0x0B 0x0C and one byte of junk
        LDIL    R1, 0x0CFF
        LDIH    R12, %hi(f_s3)
        LDIL    R12, %lo(f_s3)
        JALR    R12
        LDIH    R12, %hi(stub_done)
        LDIL    R12, %lo(stub_done)
        JR      R12

; struct Big f_big(int x, struct Big *p): the result address is passed in R1,
; x in R2, and the callee returns the address in R1.
        .globl  stub_big
        .globl  big_buf
        .data
big_buf:    .space 32
        .text
stub_big:
        ADDI    R28, R28, -16
        ST      [R28 + 0], R31
        LDIH    R1, %hi(big_buf)
        LDIL    R1, %lo(big_buf)
        ADDI    R2, R0, 9
        LDIH    R12, %hi(f_big)
        LDIL    R12, %lo(f_big)
        JALR    R12
        LDIH    R12, %hi(stub_done)
        LDIL    R12, %lo(stub_done)
        JR      R12

; The return value registers of narrow integers: the callee extends.
        .globl  stub_uchar, stub_schar
stub_uchar:
        ADDI    R28, R28, -16
        ST      [R28 + 0], R31
        LDIH    R12, %hi(f_uchar)
        LDIL    R12, %lo(f_uchar)
        JALR    R12
        LDIH    R12, %hi(stub_done)
        LDIL    R12, %lo(stub_done)
        JR      R12
stub_schar:
        ADDI    R28, R28, -16
        ST      [R28 + 0], R31
        LDIH    R12, %hi(f_schar)
        LDIL    R12, %lo(f_schar)
        JALR    R12
        LDIH    R12, %hi(stub_done)
        LDIL    R12, %lo(stub_done)
        JR      R12
