/*
 * Foundation 用の rvemu。外部の riscv_em（GPL-3.0）の CPU・MMU・PLIC をリンクし、
 * 上流の main.c と SoC の代わりにこのファイルが RAM、バス、CLINT、16550 UART、実行ループ、
 * コンソールを受け持つ。上流のコードはここに含めない。
 *
 * SRC32 は big-endian、RISC-V は little-endian。上流は値をホストの整数として読み書きするので、
 * ゲストの RAM は 4 byte ごとに並びを反転して持つ。整列した word はそのまま、halfword は
 * offset ^ 2、byte は offset ^ 3 で読み書きできる。
 *
 * PMP は強制しない。上流の pmp.c は pmpcfg を little-endian の byte 配列として読むため
 * 使わず、CSR を保持するだけの実装をここに置く。上流の clint.c も同じ理由で使わない。
 * 上流の uart_8250.c は読み出しで 4 byte を書き、送信割り込みが再開しないので使わない。
 *
 *   rvemu [-m MiB] [-d DTB] [-n 命令数] [-s] IMAGE
 *
 * IMAGE は RAM の先頭 0x80000000 に置くフラットバイナリ。Ctrl+C はシェルがこのプログラムの
 * 終了に使うので、ゲストへは Ctrl+] c で送る。Ctrl+] q で終了、Ctrl+] ] は Ctrl+] を送る。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <foundation/api.h>
#include <foundation/fnd.h>
#include <foundation/sys.h>

#include <core.h>
#include <plic.h>

#define MiB 0x100000u
#define RVEMU_DEFAULT_MIB 64u
#define UART_BASE 0x10000000u
#define UART_IRQ 10u
#define RX_SIZE 64u
/* この命令数ごとにタイマー・UART・PLIC をまとめて進める。割り込みはその分だけ遅れる。 */
#define SLICE 64u
/* この回数の slice ごとにキー入力を見る（IPC は命令の実行よりずっと重い）。 */
#define KEY_SLICES 256u
#define INSN_WFI 0x10500073u
/* アイドル中に 1 回で飛ばす時間の上限。timebase 10 MHz で 10 ms（Foundation の 1 tick）。 */
#define IDLE_STEP 100000u

/* 16550A。送信はすぐに終わるので、送信保持レジスタは常に空。 */
typedef struct {
    uint8_t ier, fcr, lcr, mcr, scr, dll, dlm;
    uint8_t thre_pending;
    uint8_t rx[RX_SIZE];
    uint32_t rx_head, rx_tail;
} uart_t;

typedef struct {
    rv_core_td core;
    uint64_t mtime, mtimecmp;
    uint32_t msip;
    plic_td plic;
    uart_t uart;
    uint8_t *ram;
    uint32_t ram_size;
    uint32_t mrom[16];
} soc_t;

static soc_t soc;

/* pmp.c の代わり。CSR の値は保持するが、アクセスは制限しない。 */
rv_ret pmp_write_csr_cfg(void *priv, privilege_level level, uint16_t index, rv_uint_xlen value) {
    (void)level;
    ((pmp_td *)priv)->cfg[index] = value;
    return rv_ok;
}
rv_ret pmp_read_csr_cfg(void *priv, privilege_level level, uint16_t index, rv_uint_xlen *value) {
    (void)level;
    *value = ((pmp_td *)priv)->cfg[index];
    return rv_ok;
}
rv_ret pmp_write_csr_addr(void *priv, privilege_level level, uint16_t index, rv_uint_xlen value) {
    (void)level;
    ((pmp_td *)priv)->addr[index] = value;
    return rv_ok;
}
rv_ret pmp_read_csr_addr(void *priv, privilege_level level, uint16_t index, rv_uint_xlen *value) {
    (void)level;
    *value = ((pmp_td *)priv)->addr[index];
    return rv_ok;
}
rv_ret pmp_mem_check(pmp_td *pmp, privilege_level level, rv_uint_xlen addr, uint8_t len, bus_access_type type) {
    (void)pmp;
    (void)level;
    (void)addr;
    (void)len;
    (void)type;
    return rv_ok;
}
static char tx[256];
static uint32_t tx_len;

static void tx_flush(void) {
    if (!tx_len)
        return;
    fflush(stdout);
    write(STDOUT_FILENO, tx, tx_len);
    tx_len = 0;
}

static void tx_char(uint8_t c) {
    if (c == '\r')
        return;
    tx[tx_len++] = (char)c;
    if (c == '\n' || tx_len == sizeof tx)
        tx_flush();
}

static void uart_receive(uint8_t c) {
    if (soc.uart.rx_head - soc.uart.rx_tail < RX_SIZE)
        soc.uart.rx[soc.uart.rx_head++ % RX_SIZE] = c;
}

/* 保留中の割り込みの IIR の値。なければ 1。 */
static uint8_t uart_cause(void) {
    if ((soc.uart.ier & 1u) && soc.uart.rx_head != soc.uart.rx_tail)
        return 0x04u;
    if ((soc.uart.ier & 2u) && soc.uart.thre_pending)
        return 0x02u;
    return 0x01u;
}

static void uart_write(uint32_t reg, uint8_t value) {
    uart_t *u = &soc.uart;
    int dlab = u->lcr & 0x80u;
    switch (reg) {
    case 0:
        if (dlab) {
            u->dll = value;
        } else {
            tx_char(value);
            u->thre_pending = 1;
        }
        break;
    case 1:
        if (dlab) {
            u->dlm = value;
        } else {
            if ((value & 2u) && !(u->ier & 2u))
                u->thre_pending = 1;
            u->ier = value & 15u;
        }
        break;
    case 2:
        u->fcr = value & 1u;
        if (value & 2u)
            u->rx_tail = u->rx_head;
        break;
    case 3: u->lcr = value; break;
    case 4: u->mcr = value; break;
    case 7: u->scr = value; break;
    default: break;
    }
}

static uint8_t uart_read(uint32_t reg) {
    uart_t *u = &soc.uart;
    int dlab = u->lcr & 0x80u;
    switch (reg) {
    case 0:
        if (dlab)
            return u->dll;
        return u->rx_head != u->rx_tail ? u->rx[u->rx_tail++ % RX_SIZE] : 0;
    case 1: return dlab ? u->dlm : u->ier;
    case 2: {
        uint8_t cause = uart_cause();
        if (cause == 0x02u)
            u->thre_pending = 0;
        return (uint8_t)(cause | (u->fcr ? 0xc0u : 0u));
    }
    case 3: return u->lcr;
    case 4: return u->mcr;
    case 5: return u->rx_head != u->rx_tail ? 0x61u : 0x60u;
    case 6: return 0xb0u;
    case 7: return u->scr;
    default: return 0;
    }
}

/* 反転して持つメモリ base への len byte のアクセス。value はホストの len byte の整数。 */
static inline void guest_access(uint8_t *base, uint32_t offset, int write, void *value, uint8_t len) {
    if (len == 4 && !(offset & 3u)) {
        uint32_t *p = (uint32_t *)(base + offset);
        if (write)
            *p = *(const uint32_t *)value;
        else
            *(uint32_t *)value = *p;
    } else if (len == 1) {
        if (write)
            base[offset ^ 3u] = *(const uint8_t *)value;
        else
            *(uint8_t *)value = base[offset ^ 3u];
    } else if (len == 2 && !(offset & 1u)) {
        uint16_t *p = (uint16_t *)(base + (offset ^ 2u));
        if (write)
            *p = *(const uint16_t *)value;
        else
            *(uint16_t *)value = *p;
    } else {
        uint8_t *v = value;
        for (uint32_t i = 0; i < len; i++) {
            if (write)
                base[(offset + i) ^ 3u] = v[len - 1u - i];
            else
                v[len - 1u - i] = base[(offset + i) ^ 3u];
        }
    }
}

/* msip、mtimecmp、mtime。64 bit のレジスタは下位 word が低いアドレス。 */
static void clint_access(uint32_t offset, int write, uint32_t *value) {
    uint64_t *reg = offset - 0x4000u < 8u ? &soc.mtimecmp : offset - 0xbff8u < 8u ? &soc.mtime : NULL;
    if (reg) {
        uint32_t shift = offset & 4u ? 32u : 0u;
        if (write)
            *reg = (*reg & ~(0xffffffffull << shift)) | ((uint64_t)*value << shift);
        else
            *value = (uint32_t)(*reg >> shift);
    } else if (offset == 0) {
        if (write)
            soc.msip = *value & 1u;
        else
            *value = soc.msip;
    } else if (!write) {
        *value = 0;
    }
}

static rv_ret bus(void *priv, privilege_level level, bus_access_type type, rv_uint_xlen addr, void *value,
                  uint8_t len) {
    (void)priv;
    uint32_t offset = (uint32_t)addr - 0x80000000u;
    if (offset < soc.ram_size && len <= soc.ram_size - offset) {
        guest_access(soc.ram, offset, type == bus_write_access, value, len);
        return rv_ok;
    }
    if ((uint32_t)addr - UART_BASE < 8u && len == 1) {
        if (type == bus_write_access)
            uart_write((uint32_t)addr - UART_BASE, *(const uint8_t *)value);
        else
            *(uint8_t *)value = uart_read((uint32_t)addr - UART_BASE);
        return rv_ok;
    }
    if ((uint32_t)addr - CLINT_BASE_ADDR < CLINT_SIZE_BYTES && len == 4) {
        clint_access((uint32_t)addr - CLINT_BASE_ADDR, type == bus_write_access, value);
        return rv_ok;
    }
    if ((uint32_t)addr - PLIC_BASE_ADDR < PLIC_SIZE_BYTES)
        return plic_bus_access(&soc.plic, level, type, addr - PLIC_BASE_ADDR, value, len);
    if (type != bus_write_access && (uint32_t)addr - MROM_BASE_ADDR < sizeof soc.mrom) {
        uint32_t at = (uint32_t)addr - MROM_BASE_ADDR;
        if (len <= sizeof soc.mrom - at) {
            guest_access((uint8_t *)soc.mrom, at, 0, value, len);
            return rv_ok;
        }
    }
    tx_flush();
    printf("rvemu: bad address 0x%08lx len %u pc 0x%08lx\n", (unsigned long)addr, (unsigned)len,
           (unsigned long)soc.core.pc);
    exit(1);
}

static long load(const char *path, uint8_t *dest, uint32_t room) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("rvemu: cannot open %s\n", path);
        return -1;
    }
    uint32_t total = 0;
    while (total < room) {
        uint32_t want = room - total < 32768u ? room - total : 32768u;
        size_t got = fread(dest + total, 1, want, f);
        if (!got)
            break;
        total += (uint32_t)got;
    }
    int extra = total == room && fgetc(f) != EOF;
    /* RAM は 0 で始まるので、端数の word もそのまま反転できる。room は 4 の倍数。 */
    uint32_t *words = (uint32_t *)dest;
    for (uint32_t i = 0; i < (total + 3u) / 4u; i++)
        words[i] = __builtin_bswap32(words[i]);
    int bad = ferror(f);
    fclose(f);
    if (bad || extra) {
        printf("rvemu: %s: %s\n", path, bad ? "read error" : "does not fit in guest RAM");
        return -1;
    }
    return (long)total;
}

/* QEMU と同じ形のリセットベクタ。a0=hartid、a1=DTB、a2=fw_dynamic 情報（使わない）。 */
static void reset_vector(uint32_t fdt) {
    const uint32_t code[] = {
        0x00000297u, /* auipc t0, 0 */
        0x02828613u, /* addi a2, t0, 40 */
        0xf1402573u, /* csrr a0, mhartid */
        0x0202a583u, /* lw a1, 32(t0) */
        0x0182a283u, /* lw t0, 24(t0) */
        0x00028067u, /* jr t0 */
        0x80000000u, 0, fdt, 0,
    };
    memcpy(soc.mrom, code, sizeof code); /* word はホストの並びのまま */
}

static int escape_pending;

/* キーを UART の受信 FIFO へ送る。Ctrl+] q なら 0 を返して終了させる。 */
static int send_key(const fnd_key_t *key) {
    char bytes[4];
    uint32_t n = 0;
    const char *seq = NULL;
    if (escape_pending) {
        escape_pending = 0;
        if (key->code == FND_KEY_CHAR && key->ch == 'q')
            return 0;
        if (key->code == FND_KEY_CHAR && key->ch == 'c')
            uart_receive(3);
        else if (key->code == FND_KEY_CHAR && key->ch == ']')
            uart_receive(29);
        return 1;
    }
    switch (key->code) {
    case FND_KEY_CHAR: {
        uint32_t c = key->ch;
        if (c == 29u || ((key->mods & FND_MOD_CTRL) && c == ']')) {
            escape_pending = 1;
            return 1;
        }
        if (key->mods & FND_MOD_CTRL) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
                c &= 31u;
        }
        if (c < 0x80u) {
            bytes[n++] = (char)c;
        } else if (c < 0x800u) {
            bytes[n++] = (char)(0xc0u | (c >> 6));
            bytes[n++] = (char)(0x80u | (c & 63u));
        } else if (c < 0x10000u) {
            bytes[n++] = (char)(0xe0u | (c >> 12));
            bytes[n++] = (char)(0x80u | ((c >> 6) & 63u));
            bytes[n++] = (char)(0x80u | (c & 63u));
        }
        break;
    }
    case FND_KEY_ENTER: seq = "\r"; break;
    case FND_KEY_BACKSPACE: seq = "\x7f"; break;
    case FND_KEY_TAB: seq = "\t"; break;
    case FND_KEY_ESC: seq = "\033"; break;
    case FND_KEY_UP: seq = "\033[A"; break;
    case FND_KEY_DOWN: seq = "\033[B"; break;
    case FND_KEY_RIGHT: seq = "\033[C"; break;
    case FND_KEY_LEFT: seq = "\033[D"; break;
    case FND_KEY_HOME: seq = "\033[H"; break;
    case FND_KEY_END: seq = "\033[F"; break;
    case FND_KEY_DELETE: seq = "\033[3~"; break;
    default: break;
    }
    if (seq)
        while (*seq)
            uart_receive((uint8_t)*seq++);
    for (uint32_t i = 0; i < n; i++)
        uart_receive((uint8_t)bytes[i]);
    return 1;
}

static uint64_t done; /* 実行した命令数。時刻と違い、アイドルで飛ばした分を含まない。 */

static int run(uint64_t limit) {
    uint32_t slices = 0;
    uint8_t mei = 0, mti = 0, msi = 0;
    /* mip & mie。保留中の割り込みがある間は毎命令処理する。Linux のアイドルループのように
     * 割り込みを数命令だけ許可する場所を、slice の切れ目では逃すため。 */
    const rv_uint_xlen *ip = soc.core.trap.m.regs[trap_reg_ip];
    const rv_uint_xlen *ie = soc.core.trap.m.regs[trap_reg_ie];
    for (;;) {
        uint32_t i;
        for (i = 0; i < SLICE;) {
            rv_core_run(&soc.core);
            i++;
            /* 例外はその命令の直後に処理しなければならない。 */
            if (soc.core.sync_trap_pending || soc.core.instruction == INSN_WFI)
                break;
            if (*ip & *ie)
                rv_core_process_interrupts(&soc.core, mei, mti, msi);
        }
        done += i;
        soc.mtime += i;

        /* WFI 中は次のタイマー割り込みへ向けて時間を飛ばす。遠いときは 1 回を IDLE_STEP に
         * 抑え、下で 1 tick 眠るので、アイドル中の時刻はほぼ実時間で進む。 */
        int idle = soc.core.instruction == INSN_WFI;
        int far = 0;
        if (idle && soc.mtimecmp > soc.mtime) {
            uint64_t skip = soc.mtimecmp - soc.mtime;
            if (skip > IDLE_STEP) {
                skip = IDLE_STEP;
                far = 1;
            }
            soc.mtime += skip;
            soc.core.curr_cycle += skip;
        }
        mti = soc.mtime >= soc.mtimecmp;
        msi = soc.msip;
        plic_update_pending(&soc.plic, UART_IRQ, uart_cause() != 0x01u);
        mei = plic_update(&soc.plic);
        rv_core_process_interrupts(&soc.core, mei, mti, msi);

        if (limit && done >= limit)
            break;
        if (++slices >= KEY_SLICES || idle) {
            slices = 0;
            tx_flush();
            fnd_key_t key;
            int keys = 0;
            while (keys < 8 && fnd_con_pollkey(&key) == FND_OK) {
                if (!send_key(&key))
                    return 0;
                keys++;
            }
            if (far && !keys)
                fnd_sys_sleep(1);
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *image = NULL, *dtb = NULL;
    uint32_t mib = RVEMU_DEFAULT_MIB;
    uint64_t limit = 0;
    int stats = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-m") && i + 1 < argc)
            mib = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc)
            dtb = argv[++i];
        else if (!strcmp(argv[i], "-n") && i + 1 < argc)
            limit = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "-s"))
            stats = 1;
        else if (argv[i][0] != '-' && !image)
            image = argv[i];
        else
            image = NULL, i = argc;
    }
    if (!image || mib < 1 || mib > 240) {
        puts("usage: rvemu [-m MiB] [-d DTB] [-n COUNT] [-s] IMAGE");
        return 2;
    }
    soc.ram_size = mib * MiB;
    soc.ram = malloc(soc.ram_size);
    if (!soc.ram) {
        printf("rvemu: cannot allocate %u MiB of guest RAM\n", (unsigned)mib);
        return 1;
    }
    /* mem_grow で得たページは 0 で埋まっているので、memset しない。 */
    uint32_t fdt = 0;
    uint32_t image_room = soc.ram_size;
    if (dtb) {
        /* DTB は RAM の末尾 64 KiB に置く。 */
        if (soc.ram_size <= 0x10000u)
            return 1;
        image_room = soc.ram_size - 0x10000u;
        if (load(dtb, soc.ram + image_room, 0x10000u) < 0)
            return 1;
        fdt = 0x80000000u + image_room;
    }
    if (load(image, soc.ram, image_room) < 0)
        return 1;
    reset_vector(fdt);
    rv_core_init(&soc.core, &soc, bus);
    soc.mtimecmp = ~0ull;

    fnd_con_set_mode(FND_CON_RAW);
    uint32_t start = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO);
    int status = run(limit);
    uint32_t ticks = (uint32_t)fnd_sys_time_get(FND_TIME_TICK_LO) - start;
    tx_flush();
    fnd_con_set_mode(FND_CON_LINE);
    if (stats)
        printf("\nrvemu: %lu instructions, %lu ticks\n", (unsigned long)done, (unsigned long)ticks);
    return status;
}
