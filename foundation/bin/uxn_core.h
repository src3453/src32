#ifndef FOUNDATION_UXN_CORE_H
#define FOUNDATION_UXN_CORE_H
#include <stdint.h>

/* Uxn CPU (Uxntal): 64 KiB of addressable RAM, a 256-byte device page and
 * two 256-byte circular stacks. An instruction is one byte: the low five
 * bits select the opcode, 0x20 is short mode, 0x40 return mode and 0x80 keep
 * mode. The 0x00 base value is contextual (BRK, JCI, JMI, JSI, LIT...).
 *
 * The core is independent of Foundation: device reads and writes go to the
 * optional dei/deo hooks, and otherwise the device page is plain memory.
 * Semantics follow the Varvara 79K reference implementation; see
 * doc/spec_Foundation_uxn.md. */

typedef struct uxn_vm uxn_vm;
typedef uint8_t (*uxn_dei_fn)(uxn_vm *u, uint8_t port);
typedef void (*uxn_deo_fn)(uxn_vm *u, uint8_t port, uint8_t value);

struct uxn_vm {
    uint8_t *ram; /* 0x10000 bytes (bank 0) */
    uint8_t dev[0x100];
    uint8_t wst[0x100], rst[0x100];
    uint8_t wptr, rptr; /* next free index; the stacks wrap at 0x100 */
    void *ctx;
    uxn_dei_fn dei;
    uxn_deo_fn deo;
};

static inline uint16_t uxn_peek2(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static inline void uxn_poke2(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline uint8_t uxn_dei(uxn_vm *u, uint8_t port) {
    return u->dei ? u->dei(u, port) : u->dev[port];
}

static inline void uxn_deo(uxn_vm *u, uint8_t port, uint8_t value) {
    u->dev[port] = value;
    if (u->deo) u->deo(u, port, value);
}

static void uxn_eval(uxn_vm *u, uint16_t vector) {
    uint8_t *ram = u->ram;
    uint16_t pc = vector;

/* The operand at o bytes from the top (1 is the top byte). The uint8_t cast
 * makes the stack circular: reading below an empty stack wraps to 0xff. */
#define URD(stk, sp, o) ((stk)[(uint8_t)((sp) - (o))])
/* A value whose size depends on short mode: byte at ob, or high at oh and
 * low at ol. */
#define UVAL(d, stk, sp, ob, oh, ol) \
    ((d) ? (uint16_t)((URD(stk, sp, oh) << 8) | URD(stk, sp, ol)) : URD(stk, sp, ob))
#define UPOP(sp, n) ((sp) = (uint8_t)((sp) - (n)))

    for (;;) {
        uint8_t ins = ram[pc++];
        int d = (ins & 0x20) != 0; /* short mode */
        int k = (ins & 0x80) != 0; /* keep mode */
        int r = (ins & 0x40) != 0; /* return mode: swap the stacks */
        uint8_t *astk = r ? u->rst : u->wst;
        uint8_t *asp = r ? &u->rptr : &u->wptr;
        uint8_t *bstk = r ? u->wst : u->rst;
        uint8_t *bsp = r ? &u->wptr : &u->rptr;

        if ((ins & 0x1f) == 0) {
            switch (ins) {
            case 0x00: /* BRK */
                return;
            case 0x20: { /* JCI: pop a condition byte, then jump by the next short */
                uint16_t a = uxn_peek2(ram + pc);
                pc = (uint16_t)(pc + 2);
                uint8_t c = URD(u->wst, u->wptr, 1);
                UPOP(u->wptr, 1);
                if (c) pc = (uint16_t)(pc + a);
                break;
            }
            case 0x40: { /* JMI */
                uint16_t a = uxn_peek2(ram + pc);
                pc = (uint16_t)(pc + 2 + a);
                break;
            }
            case 0x60: { /* JSI */
                uint16_t a = uxn_peek2(ram + pc);
                pc = (uint16_t)(pc + 2);
                u->rst[u->rptr++] = (uint8_t)(pc >> 8);
                u->rst[u->rptr++] = (uint8_t)pc;
                pc = (uint16_t)(pc + a);
                break;
            }
            case 0x80: /* LIT */
                u->wst[u->wptr++] = ram[pc++];
                break;
            case 0xa0: /* LIT2 */
                u->wst[u->wptr++] = ram[pc++];
                u->wst[u->wptr++] = ram[pc++];
                break;
            case 0xc0: /* LITr */
                u->rst[u->rptr++] = ram[pc++];
                break;
            case 0xe0: /* LIT2r */
                u->rst[u->rptr++] = ram[pc++];
                u->rst[u->rptr++] = ram[pc++];
                break;
            default:
                return; /* unreachable: the low five bits are zero */
            }
            continue;
        }

        switch (ins & 0x1f) {
        case 0x01: { /* INC */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            if (!k) UPOP(*asp, d ? 2 : 1);
            if (d) { astk[(*asp)++] = (uint8_t)((x + 1) >> 8); astk[(*asp)++] = (uint8_t)(x + 1); }
            else astk[(*asp)++] = (uint8_t)(x + 1);
            break;
        }
        case 0x02: /* POP */
            if (!k) UPOP(*asp, d ? 2 : 1);
            break;
        case 0x03: { /* NIP */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            if (!k) UPOP(*asp, d ? 4 : 2);
            if (d) { astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x; }
            else astk[(*asp)++] = (uint8_t)x;
            break;
        }
        case 0x04: { /* SWP */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            uint16_t y = UVAL(d, astk, *asp, 2, 4, 3);
            if (!k) UPOP(*asp, d ? 4 : 2);
            if (d) {
                astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)(y >> 8); astk[(*asp)++] = (uint8_t)y;
            } else {
                astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)y;
            }
            break;
        }
        case 0x05: { /* ROT */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            uint16_t y = UVAL(d, astk, *asp, 2, 4, 3);
            uint16_t z = UVAL(d, astk, *asp, 3, 6, 5);
            if (!k) UPOP(*asp, d ? 6 : 3);
            if (d) {
                astk[(*asp)++] = (uint8_t)(y >> 8); astk[(*asp)++] = (uint8_t)y;
                astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)(z >> 8); astk[(*asp)++] = (uint8_t)z;
            } else {
                astk[(*asp)++] = (uint8_t)y;
                astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)z;
            }
            break;
        }
        case 0x06: { /* DUP */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            if (!k) UPOP(*asp, d ? 2 : 1);
            if (d) {
                astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x;
            } else {
                astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)x;
            }
            break;
        }
        case 0x07: { /* OVR */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            uint16_t y = UVAL(d, astk, *asp, 2, 4, 3);
            if (!k) UPOP(*asp, d ? 4 : 2);
            if (d) {
                astk[(*asp)++] = (uint8_t)(y >> 8); astk[(*asp)++] = (uint8_t)y;
                astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)(y >> 8); astk[(*asp)++] = (uint8_t)y;
            } else {
                astk[(*asp)++] = (uint8_t)y;
                astk[(*asp)++] = (uint8_t)x;
                astk[(*asp)++] = (uint8_t)y;
            }
            break;
        }
        case 0x08: case 0x09: case 0x0a: case 0x0b: { /* EQU NEQ GTH LTH */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            uint16_t y = UVAL(d, astk, *asp, 2, 4, 3);
            uint8_t result;
            if (!k) UPOP(*asp, d ? 4 : 2);
            if ((ins & 0x1f) == 0x08) result = (uint8_t)(x == y);
            else if ((ins & 0x1f) == 0x09) result = (uint8_t)(x != y);
            else if ((ins & 0x1f) == 0x0a) result = (uint8_t)(y > x);
            else result = (uint8_t)(y < x);
            astk[(*asp)++] = result;
            break;
        }
        case 0x0c: { /* JMP */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            if (!k) UPOP(*asp, d ? 2 : 1);
            pc = d ? x : (uint16_t)(pc + (int8_t)(uint8_t)x);
            break;
        }
        case 0x0d: { /* JCN */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            uint8_t c = URD(astk, *asp, d ? 3u : 2u);
            if (!k) UPOP(*asp, d ? 3 : 2);
            if (c) pc = d ? x : (uint16_t)(pc + (int8_t)(uint8_t)x);
            break;
        }
        case 0x0e: { /* JSR */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            if (!k) UPOP(*asp, d ? 2 : 1);
            bstk[(*bsp)++] = (uint8_t)(pc >> 8);
            bstk[(*bsp)++] = (uint8_t)pc;
            pc = d ? x : (uint16_t)(pc + (int8_t)(uint8_t)x);
            break;
        }
        case 0x0f: { /* STH */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            if (!k) UPOP(*asp, d ? 2 : 1);
            if (d) { bstk[(*bsp)++] = (uint8_t)(x >> 8); bstk[(*bsp)++] = (uint8_t)x; }
            else bstk[(*bsp)++] = (uint8_t)x;
            break;
        }
        case 0x10: { /* LDZ */
            uint8_t a = URD(astk, *asp, 1);
            uint16_t x;
            if (!k) UPOP(*asp, 1);
            x = ram[a];
            if (d) x = (uint16_t)((uint16_t)x << 8 | ram[(uint8_t)(a + 1)]);
            if (d) { astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x; }
            else astk[(*asp)++] = (uint8_t)x;
            break;
        }
        case 0x11: { /* STZ */
            uint8_t a = URD(astk, *asp, 1);
            uint16_t x = UVAL(d, astk, *asp, 2, 3, 2);
            if (!k) UPOP(*asp, d ? 3 : 2);
            if (d) { ram[a] = (uint8_t)(x >> 8); ram[(uint8_t)(a + 1)] = (uint8_t)x; }
            else ram[a] = (uint8_t)x;
            break;
        }
        case 0x12: { /* LDR */
            uint8_t a = URD(astk, *asp, 1);
            uint16_t addr = (uint16_t)(pc + (int8_t)a);
            uint16_t x;
            if (!k) UPOP(*asp, 1);
            x = ram[addr];
            if (d) x = (uint16_t)((uint16_t)x << 8 | ram[(uint16_t)(addr + 1)]);
            if (d) { astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x; }
            else astk[(*asp)++] = (uint8_t)x;
            break;
        }
        case 0x13: { /* STR */
            uint8_t a = URD(astk, *asp, 1);
            uint16_t addr = (uint16_t)(pc + (int8_t)a);
            uint16_t x = UVAL(d, astk, *asp, 2, 3, 2);
            if (!k) UPOP(*asp, d ? 3 : 2);
            if (d) { ram[addr] = (uint8_t)(x >> 8); ram[(uint16_t)(addr + 1)] = (uint8_t)x; }
            else ram[addr] = (uint8_t)x;
            break;
        }
        case 0x14: { /* LDA */
            uint16_t a = (uint16_t)((URD(astk, *asp, 2) << 8) | URD(astk, *asp, 1));
            uint16_t x;
            if (!k) UPOP(*asp, 2);
            x = ram[a];
            if (d) x = (uint16_t)((uint16_t)x << 8 | ram[(uint16_t)(a + 1)]);
            if (d) { astk[(*asp)++] = (uint8_t)(x >> 8); astk[(*asp)++] = (uint8_t)x; }
            else astk[(*asp)++] = (uint8_t)x;
            break;
        }
        case 0x15: { /* STA */
            uint16_t a = (uint16_t)((URD(astk, *asp, 2) << 8) | URD(astk, *asp, 1));
            uint16_t x = UVAL(d, astk, *asp, 3, 4, 3);
            if (!k) UPOP(*asp, d ? 4 : 3);
            if (d) { ram[a] = (uint8_t)(x >> 8); ram[(uint16_t)(a + 1)] = (uint8_t)x; }
            else ram[a] = (uint8_t)x;
            break;
        }
        case 0x16: { /* DEI */
            uint8_t a = URD(astk, *asp, 1);
            uint8_t x;
            if (!k) UPOP(*asp, 1);
            x = uxn_dei(u, a);
            if (d) {
                astk[(*asp)++] = x;
                astk[(*asp)++] = u->dev[(uint8_t)(a + 1)];
            } else astk[(*asp)++] = x;
            break;
        }
        case 0x17: { /* DEO */
            uint8_t a = URD(astk, *asp, 1);
            uint16_t x = UVAL(d, astk, *asp, 2, 3, 2);
            if (!k) UPOP(*asp, d ? 3 : 2);
            if (d) u->dev[a] = (uint8_t)(x >> 8);
            uxn_deo(u, (uint8_t)(a + (d ? 1 : 0)), (uint8_t)x);
            break;
        }
        case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: { /* ADD SUB MUL DIV AND ORA EOR */
            uint16_t x = UVAL(d, astk, *asp, 1, 2, 1);
            uint16_t y = UVAL(d, astk, *asp, 2, 4, 3);
            uint16_t result;
            if (!k) UPOP(*asp, d ? 4 : 2);
            switch (ins & 0x1f) {
            case 0x18: result = (uint16_t)(y + x); break;
            case 0x19: result = (uint16_t)(y - x); break;
            case 0x1a: result = (uint16_t)((uint32_t)y * x); break;
            case 0x1b: result = x ? (uint16_t)(y / x) : 0; break;
            case 0x1c: result = (uint16_t)(y & x); break;
            case 0x1d: result = (uint16_t)(y | x); break;
            default: result = (uint16_t)(y ^ x); break;
            }
            if (d) { astk[(*asp)++] = (uint8_t)(result >> 8); astk[(*asp)++] = (uint8_t)result; }
            else astk[(*asp)++] = (uint8_t)result;
            break;
        }
        case 0x1f: { /* SFT: the shift byte is always one byte */
            uint8_t shift = URD(astk, *asp, 1);
            uint16_t x = UVAL(d, astk, *asp, 2, 3, 2);
            uint16_t result;
            if (!k) UPOP(*asp, d ? 3 : 2);
            result = (uint16_t)((x >> (shift & 0xf)) << (shift >> 4));
            if (d) { astk[(*asp)++] = (uint8_t)(result >> 8); astk[(*asp)++] = (uint8_t)result; }
            else astk[(*asp)++] = (uint8_t)result;
            break;
        }
        default:
            return; /* unreachable */
        }
    }

#undef URD
#undef UVAL
#undef UPOP
}
#endif
