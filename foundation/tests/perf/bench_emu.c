/* Emulator host-speed benchmark: a busy U-mode Foundation process whose
 * work is dominated by loads, stores and calls (what llvm-src32 C code does).
 * The guest work is fixed, so the host time of a testbench run measures how
 * fast the emulator executes translated user code. See README.md. */
#include <foundation/sys.h>

#define WORDS 4096u
#define NODES 1024u
#define PASSES 300u

static uint32_t table[WORDS];
static uint8_t bytes_a[8192];
static uint8_t bytes_b[8192];

struct node {
    struct node *next;
    uint32_t value;
    uint16_t small;
    uint8_t tag;
};

static struct node nodes[NODES];

static __attribute__((noinline)) uint32_t mix(uint32_t a, uint32_t b) {
    return (a ^ (b << 5)) + (b >> 3) + 0x9E3779B9u;
}

static uint32_t words_pass(uint32_t seed) {
    for (uint32_t i = 0; i < WORDS; ++i)
        table[i] = mix(table[i], seed + i);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < WORDS; ++i)
        sum += table[(i * 7u) & (WORDS - 1u)];
    return sum;
}

static uint32_t bytes_pass(uint32_t seed) {
    for (uint32_t i = 0; i < sizeof bytes_a; ++i)
        bytes_a[i] = (uint8_t)(seed + i * 3u);
    for (uint32_t i = 0; i < sizeof bytes_a; ++i)
        bytes_b[i] = bytes_a[sizeof bytes_a - 1u - i];
    uint32_t sum = 0;
    for (uint32_t i = 0; i < sizeof bytes_b; ++i)
        sum = sum * 31u + bytes_b[i];
    return sum;
}

static uint32_t list_pass(uint32_t seed) {
    uint32_t sum = 0;
    for (struct node *n = &nodes[0]; n; n = n->next) {
        n->value += seed;
        n->small = (uint16_t)(n->small + n->tag);
        sum += n->value ^ n->small;
    }
    return sum;
}

int main(void) {
    for (uint32_t i = 0; i < NODES; ++i) {
        nodes[i].next = &nodes[(i * 37u + 1u) & (NODES - 1u)];
        nodes[i].tag = (uint8_t)i;
    }
    /* i -> 37i+1 mod 1024 is one cycle through every node: cut it before 0. */
    for (uint32_t i = 0; i < NODES; ++i)
        if (nodes[i].next == &nodes[0])
            nodes[i].next = 0;
    uint32_t check = 0;
    for (uint32_t pass = 0; pass < PASSES; ++pass)
        check += words_pass(pass) + bytes_pass(pass) + list_pass(pass);
    static const char hex[] = "0123456789ABCDEF";
    char line[24] = "BENCH_EMU ";
    uint32_t length = 10;
    for (int32_t shift = 28; shift >= 0; shift -= 4)
        line[length++] = hex[(check >> shift) & 15u];
    line[length++] = '\n';
    fnd_sys_debug_write(line, length);
    return 0;
}
