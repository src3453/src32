/* Host tests for the Uxn CPU core included by the Foundation command. */
#include "../../bin/uxn_core.h"
#include <string.h>

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)

static uint8_t ram[0x10000];
static uxn_vm vm;
static uint16_t at;

static void reset(void) {
    memset(ram, 0, sizeof ram);
    memset(&vm, 0, sizeof vm);
    vm.ram = ram;
    at = 0x100;
}

static void emit(uint8_t b) { ram[at++] = b; }
static void lit(uint8_t b) { emit(0x80); emit(b); }
static void lit2(uint16_t v) { emit(0xa0); emit((uint8_t)(v >> 8)); emit((uint8_t)v); }
static void litr(uint8_t b) { emit(0xc0); emit(b); }
static void brk(void) { emit(0x00); }
static void run(void) { uxn_eval(&vm, 0x100); }

int test_literals_and_stack(void) {
    reset();
    lit(0x12); lit(0x34); brk(); run();
    CHECK(vm.wptr == 2 && vm.wst[0] == 0x12 && vm.wst[1] == 0x34);
    CHECK(vm.rptr == 0);
    reset();
    lit2(0xabcd); brk(); run();
    CHECK(vm.wptr == 2 && vm.wst[0] == 0xab && vm.wst[1] == 0xcd);
    reset();
    litr(0x11); litr(0x22); brk(); run();
    CHECK(vm.rptr == 2 && vm.rst[0] == 0x11 && vm.rst[1] == 0x22 && vm.wptr == 0);
    reset();
    emit(0xe0); emit(0x12); emit(0x34); brk(); run();
    CHECK(vm.rptr == 2 && vm.rst[0] == 0x12 && vm.rst[1] == 0x34);

    /* NIP, SWP, ROT, DUP, OVR in byte mode. */
    reset();
    lit(0x12); lit(0x34); emit(0x03); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x34);
    reset();
    lit(0x12); lit(0x34); emit(0x04); brk(); run();
    CHECK(vm.wptr == 2 && vm.wst[0] == 0x34 && vm.wst[1] == 0x12);
    reset();
    lit(0x12); lit(0x34); lit(0x56); emit(0x05); brk(); run();
    CHECK(vm.wptr == 3 && vm.wst[0] == 0x34 && vm.wst[1] == 0x56 && vm.wst[2] == 0x12);
    reset();
    lit(0x12); emit(0x06); brk(); run();
    CHECK(vm.wptr == 2 && vm.wst[0] == 0x12 && vm.wst[1] == 0x12);
    reset();
    lit(0x12); lit(0x34); emit(0x07); brk(); run();
    CHECK(vm.wptr == 3 && vm.wst[0] == 0x12 && vm.wst[1] == 0x34 && vm.wst[2] == 0x12);

    /* Short mode and keep mode. */
    reset();
    lit2(0x1234); lit2(0x5678); emit(0x24); brk(); run();
    CHECK(vm.wptr == 4 && vm.wst[0] == 0x56 && vm.wst[1] == 0x78 && vm.wst[2] == 0x12 && vm.wst[3] == 0x34);
    reset();
    lit(1); lit(2); emit(0x06 | 0x80); brk(); run();
    CHECK(vm.wptr == 4 && vm.wst[0] == 1 && vm.wst[1] == 2 && vm.wst[2] == 2 && vm.wst[3] == 2);
    return 0;
}

int test_arithmetic(void) {
    reset();
    lit(0x12); lit(0x34); emit(0x18); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x46);
    reset();
    lit2(0x1234); lit2(0x0102); emit(0x38); brk(); run();
    CHECK(vm.wptr == 2 && vm.wst[0] == 0x13 && vm.wst[1] == 0x36);
    reset();
    lit(0x12); lit(0x34); emit(0x98); brk(); run();
    CHECK(vm.wptr == 3 && vm.wst[0] == 0x12 && vm.wst[1] == 0x34 && vm.wst[2] == 0x46);

    reset();
    litr(5); litr(3); emit(0x58); brk(); run();
    CHECK(vm.rptr == 1 && vm.rst[0] == 8);
    reset();
    litr(5); litr(3); emit(0x58); emit(0x4f); brk(); run();
    CHECK(vm.rptr == 0 && vm.wptr == 1 && vm.wst[0] == 8);

    reset();
    lit(0x12); lit(0x34); emit(0x19); brk(); run();
    CHECK(vm.wst[0] == 0xde);
    reset();
    lit(0x12); lit(0x34); emit(0x1a); brk(); run();
    CHECK(vm.wst[0] == 0xa8);
    reset();
    lit(0x34); lit(0x12); emit(0x1b); brk(); run();
    CHECK(vm.wst[0] == 2);
    reset();
    lit(0x12); lit(0x00); emit(0x1b); brk(); run();
    CHECK(vm.wst[0] == 0);
    reset();
    lit(0xf0); lit(0x0f); emit(0x1c); brk(); run();
    CHECK(vm.wst[0] == 0);
    reset();
    lit(0xf0); lit(0x0f); emit(0x1d); brk(); run();
    CHECK(vm.wst[0] == 0xff);
    reset();
    lit(0xf0); lit(0x0f); emit(0x1e); brk(); run();
    CHECK(vm.wst[0] == 0xff);
    reset();
    lit(0x01); lit(0x02); emit(0x08); brk(); run();
    CHECK(vm.wst[0] == 0);
    reset();
    lit(0x01); lit(0x02); emit(0x09); brk(); run();
    CHECK(vm.wst[0] == 1);
    reset();
    lit(0x02); lit(0x01); emit(0x0a); brk(); run();
    CHECK(vm.wst[0] == 1);
    reset();
    lit(0x01); lit(0x02); emit(0x0b); brk(); run();
    CHECK(vm.wst[0] == 1);

    /* INC, INC2, POP, POP2. */
    reset();
    lit(0xff); emit(0x01); brk(); run();
    CHECK(vm.wst[0] == 0);
    reset();
    lit2(0x00ff); emit(0x21); brk(); run();
    CHECK(vm.wst[0] == 0x01 && vm.wst[1] == 0x00);
    reset();
    lit(1); lit(2); emit(0x02); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 1);
    reset();
    lit2(0x1234); emit(0x22); brk(); run();
    CHECK(vm.wptr == 0);
    return 0;
}

int test_shifts(void) {
    reset();
    lit(0xff); lit(0x03); emit(0x1f); brk(); run();
    CHECK(vm.wst[0] == 0x1f);
    reset();
    lit(0xff); lit(0x20); emit(0x1f); brk(); run();
    CHECK(vm.wst[0] == 0xfc);
    reset();
    lit(0xff); lit(0x23); emit(0x1f); brk(); run();
    CHECK(vm.wst[0] == 0x7c);
    reset();
    lit2(0xffff); lit(0x04); emit(0x3f); brk(); run();
    CHECK(vm.wst[0] == 0x0f && vm.wst[1] == 0xff);
    reset();
    lit(0xff); lit(0x03); emit(0x9f); brk(); run();
    CHECK(vm.wptr == 3 && vm.wst[2] == 0x1f);
    return 0;
}

int test_memory(void) {
    reset();
    ram[0x20] = 0x7a;
    lit(0x20); emit(0x10); brk(); run();
    CHECK(vm.wst[0] == 0x7a);
    reset();
    lit(0x99); lit(0x20); emit(0x11); brk(); run();
    CHECK(ram[0x20] == 0x99);
    reset();
    lit2(0xabcd); lit(0x20); emit(0x31); brk(); run();
    CHECK(ram[0x20] == 0xab && ram[0x21] == 0xcd);
    reset();
    ram[0x0300] = 0x5a;
    lit2(0x0300); emit(0x14); brk(); run();
    CHECK(vm.wst[0] == 0x5a);
    reset();
    ram[0x0300] = 0x5a; ram[0x0301] = 0x6b;
    lit2(0x0300); emit(0x34); brk(); run();
    CHECK(vm.wst[0] == 0x5a && vm.wst[1] == 0x6b);
    reset();
    lit(0x5a); lit2(0x0300); emit(0x15); brk(); run();
    CHECK(ram[0x0300] == 0x5a && vm.wptr == 0);
    reset();
    lit2(0xabcd); lit2(0x0300); emit(0x35); brk(); run();
    CHECK(ram[0x0300] == 0xab && ram[0x0301] == 0xcd);
    reset();
    ram[0x105] = 0x66;
    lit(0x02); emit(0x12); brk(); run();
    CHECK(vm.wst[0] == 0x66);
    reset();
    lit(0x77); lit(0x02); emit(0x13); brk(); run();
    CHECK(ram[0x107] == 0x77);
    reset();
    ram[0x20] = 0x44;
    lit(0x20); emit(0x90); brk(); run();
    CHECK(vm.wptr == 2 && vm.wst[0] == 0x20 && vm.wst[1] == 0x44);
    return 0;
}

int test_control_flow(void) {
    /* JMP relative: the opcode is at 0x102, so PC is 0x103 and a zero
     * displacement lands on the LIT at 0x103. */
    reset();
    lit(0x00); emit(0x0c);
    lit(0x99); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x99);
    /* JMP2 absolute. */
    reset();
    lit2(0x0104); emit(0x2c);
    lit(0x99); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x99);
    /* JCN taken and not taken. The false path falls through to BRK. */
    reset();
    lit(1); lit(0x01); emit(0x0d);
    brk(); lit(0x99); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x99);
    reset();
    lit(0); lit(0x01); emit(0x0d);
    brk(); lit(0x99); brk(); run();
    CHECK(vm.wptr == 0);
    /* JCN2 with a short target. */
    reset();
    lit(1); lit2(0x0106); emit(0x2d);
    lit(0x99); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x99);
    /* JSR2 / JMP2r. */
    reset();
    lit2(0x0105); emit(0x2e); /* call 0x105 */
    brk();
    lit(0x42); emit(0x6c); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x42 && vm.rptr == 0);
    /* JCI/JMI. */
    reset();
    lit(1); emit(0x20); emit(0x00); emit(0x02);
    brk(); brk(); lit(0x99); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x99);
    reset();
    lit(0); emit(0x20); emit(0x00); emit(0x02);
    brk(); brk(); lit(0x99); brk(); run();
    CHECK(vm.wptr == 0);
    reset();
    emit(0x40); emit(0x00); emit(0x02);
    brk(); brk(); lit(0x99); brk(); run();
    CHECK(vm.wptr == 1 && vm.wst[0] == 0x99);
    reset();
    emit(0x60); emit(0x00); emit(0x02);
    brk(); brk(); lit(0x99); brk(); run();
    CHECK(vm.rptr == 2 && vm.rst[0] == 0x01 && vm.rst[1] == 0x03 && vm.wst[0] == 0x99);
    return 0;
}

static uint8_t seen_port;
static uint8_t device_value;
static uint8_t test_dei(uxn_vm *u, uint8_t port) {
    (void)u;
    seen_port = port;
    return device_value;
}
static void test_deo(uxn_vm *u, uint8_t port, uint8_t value) {
    seen_port = port;
    u->dev[0xee] = value;
}

int test_devices_and_wrap(void) {
    reset();
    vm.dei = test_dei; vm.deo = test_deo;
    device_value = 0xaa;
    lit(0x10); emit(0x16); brk(); run();
    CHECK(vm.wst[0] == 0xaa && seen_port == 0x10);
    reset();
    vm.dei = test_dei; vm.deo = test_deo;
    device_value = 0xaa; vm.dev[0x11] = 0xbb;
    lit(0x10); emit(0x36); brk(); run();
    CHECK(vm.wst[0] == 0xaa && vm.wst[1] == 0xbb && seen_port == 0x10);
    reset();
    vm.dei = test_dei; vm.deo = test_deo;
    lit(0xbb); lit(0x20); emit(0x17); brk(); run();
    CHECK(vm.dev[0x20] == 0xbb && vm.dev[0xee] == 0xbb && seen_port == 0x20);
    reset();
    vm.dei = test_dei; vm.deo = test_deo;
    lit2(0xccdd); lit(0x20); emit(0x37); brk(); run();
    CHECK(vm.dev[0x20] == 0xcc && vm.dev[0x21] == 0xdd && seen_port == 0x21);

    /* The stacks wrap at 256; a read below an empty stack reads 0xff. */
    reset();
    vm.wptr = 0xff;
    lit(0x11); brk(); run();
    CHECK(vm.wptr == 0 && vm.wst[0xff] == 0x11);
    reset();
    vm.wptr = 0; emit(0x02); brk(); run();
    CHECK(vm.wptr == 0xff);
    reset();
    emit(0xc0); emit(0x22); brk(); run();
    CHECK(vm.rptr == 1 && vm.rst[0] == 0x22);
    return 0;
}

int test_modes(void) {
    /* STH and STHr move between the stacks. */
    reset();
    lit(0x12); emit(0x0f); brk(); run();
    CHECK(vm.wptr == 0 && vm.rptr == 1 && vm.rst[0] == 0x12);
    reset();
    litr(0x34); emit(0x4f); brk(); run();
    CHECK(vm.rptr == 0 && vm.wptr == 1 && vm.wst[0] == 0x34);
    reset();
    lit2(0x1234); emit(0x2f); brk(); run();
    CHECK(vm.wptr == 0 && vm.rptr == 2 && vm.rst[0] == 0x12 && vm.rst[1] == 0x34);
    /* DUP2, OVR2, ROT2. */
    reset();
    lit2(0x1234); emit(0x26); brk(); run();
    CHECK(vm.wptr == 4 && vm.wst[0] == 0x12 && vm.wst[1] == 0x34 && vm.wst[2] == 0x12 && vm.wst[3] == 0x34);
    reset();
    lit2(0x1234); lit2(0x5678); emit(0x27); brk(); run();
    CHECK(vm.wptr == 6 && vm.wst[0] == 0x12 && vm.wst[1] == 0x34 && vm.wst[2] == 0x56 &&
          vm.wst[3] == 0x78 && vm.wst[4] == 0x12 && vm.wst[5] == 0x34);
    reset();
    lit2(0x1234); lit2(0x5678); lit2(0x9abc); emit(0x25); brk(); run();
    CHECK(vm.wptr == 6 && vm.wst[0] == 0x56 && vm.wst[1] == 0x78 && vm.wst[2] == 0x9a &&
          vm.wst[3] == 0xbc && vm.wst[4] == 0x12 && vm.wst[5] == 0x34);
    /* NIP2 and SWP2. */
    reset();
    lit2(0x1234); lit2(0x5678); emit(0x23); brk(); run();
    CHECK(vm.wptr == 2 && vm.wst[0] == 0x56 && vm.wst[1] == 0x78);
    reset();
    lit2(0x1234); lit2(0x5678); emit(0x24); brk(); run();
    CHECK(vm.wptr == 4 && vm.wst[0] == 0x56 && vm.wst[1] == 0x78 && vm.wst[2] == 0x12 && vm.wst[3] == 0x34);
    return 0;
}
