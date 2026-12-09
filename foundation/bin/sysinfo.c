/* sysinfo (doc/spec_Foundation_shell.md §10.3): a fastfetch-like one-screen
 * summary. The facts come from sys_info sel 0 (OS, tick rate, memory,
 * processes) and sel 3 (VRAM, PCMRAM), FS_VOLUME_INFO for "/", and the
 * console service (size, display mode, keyboard layout).
 *
 * One row per fact; the first rows carry a small logo when STDOUT is the
 * console and the display is wide enough. Colors use SGR only when STDOUT
 * is the console and NO_COLOR is not in the environment, so redirected
 * output is plain text. A probe that fails prints "n/a (<message>)" and
 * the summary continues; only sys_info sel 0 is required. */
#include "cmd.h"

#define LOGO_ROWS 10u
#define LOGO_WIDTH 13u
#define INFO_WIDTH 51u /* widest value row, for fitting the logo beside it */

static const char *const logo[LOGO_ROWS] = {
    "   ##########",
    "   ##########",
    "   ##",
    "   ##",
    "   ########",
    "   ########",
    "   ##",
    "   ##",
    "   ##",
    "   ##",
};

static const char *const palette[] = {
    "\033[96m", "\033[92m", "\033[93m", "\033[95m", "\033[94m", "\033[91m",
};
#define PALETTE_COUNT (sizeof palette / sizeof palette[0])

static int colored, logo_shown;
static uint32_t row;

static void out_u64(uint64_t value) {
    char text[21];
    uint32_t n = 0;
    do {
        text[n++] = (char)('0' + (uint32_t)(value % 10u));
        value /= 10u;
    } while (value);
    text[n] = 0;
    for (uint32_t i = 0; i < n / 2u; ++i) {
        char t = text[i];
        text[i] = text[n - 1u - i];
        text[n - 1u - i] = t;
    }
    cmd_out(text);
}

/* The largest 1024-based unit, one decimal, omitting .0 (same rule as
 * diskinfo). A 1024 boundary promotes to the next unit. */
static void out_size(uint64_t value) {
    static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    uint32_t unit = 0;
    uint64_t divisor = 1u;
    while (unit + 1u < sizeof units / sizeof units[0] && divisor <= value / 1024u) {
        divisor *= 1024u;
        ++unit;
    }
    uint64_t whole = value / divisor;
    uint64_t tenths = 0;
    if (unit) {
        tenths = (value % divisor * 10u + divisor / 2u) / divisor;
        if (tenths == 10u) {
            tenths = 0;
            if (++whole == 1024u && unit + 1u < sizeof units / sizeof units[0]) {
                whole = 1;
                ++unit;
            }
        }
    }
    out_u64(whole);
    if (tenths) {
        cmd_out(".");
        out_u64(tenths);
    }
    cmd_out(" ");
    cmd_out(units[unit]);
}

/* A NAME (values ignored) in the startup environment, e.g. NO_COLOR. */
static int env_present(const char *name) {
    uint32_t len = cmd_len(name);
    for (uint32_t i = 0; i < fnd_envc(); ++i) {
        const char *item = fnd_env(i);
        uint32_t j = 0;
        while (j < len && item[j] == name[j])
            ++j;
        if (j == len && item[j] == '=')
            return 1;
    }
    return 0;
}

static void begin_row(void) {
    if (!logo_shown)
        return;
    uint32_t width = 0;
    if (row < LOGO_ROWS) {
        const char *art = logo[row];
        width = cmd_len(art);
        if (colored)
            cmd_out("\033[96m");
        cmd_out(art);
        if (colored)
            cmd_out("\033[0m");
    }
    for (; width < LOGO_WIDTH + 2u; ++width)
        cmd_out(" ");
}

static void field(const char *name) {
    begin_row();
    if (colored)
        cmd_out(palette[row % PALETTE_COUNT]);
    cmd_out(name);
    if (colored)
        cmd_out("\033[0m");
    cmd_out(": ");
}

static void end_row(void) {
    cmd_out("\n");
    ++row;
}

static void unavailable(int32_t code) {
    cmd_out("n/a (");
    cmd_out(fnd_strerror(code));
    cmd_out(")");
}

/* Redirected STDOUT is a file (or pipe) stream; only the console reports
 * FND_TYPE_CONSOLE (API spec §8.3). */
static int stdout_is_console(void) {
    fnd_stat_t st;
    return fnd_stream_stat(fnd_std_out(), &st) == FND_OK && st.type == FND_TYPE_CONSOLE;
}

static const char *format_name(uint32_t fs_type) {
    switch (fs_type) {
    case FND_VOL_FS2: return "FS2";
    case FND_VOL_DSFS: return "DSFS";
    case FND_VOL_RAM: return "RAM";
    case FND_VOL_VIRTUAL: return "virtual";
    case FND_VOL_NET: return "network";
    default: return "unknown";
    }
}

static void uptime_row(uint32_t hz) {
    field("Uptime");
    int32_t hi = fnd_sys_time_get(FND_TIME_TICK_HI);
    int32_t lo = fnd_sys_time_get(FND_TIME_TICK_LO);
    if (hi < 0 || lo < 0 || !hz) {
        unavailable(hi < 0 ? hi : lo < 0 ? lo : FND_E_UNSUPPORTED);
        end_row();
        return;
    }
    uint64_t seconds = ((((uint64_t)(uint32_t)hi << 32) | (uint32_t)lo)) / hz;
    uint32_t days = (uint32_t)(seconds / 86400u);
    uint32_t hours = (uint32_t)(seconds / 3600u % 24u);
    uint32_t minutes = (uint32_t)(seconds / 60u % 60u);
    uint32_t rest = (uint32_t)(seconds % 60u);
    if (days) {
        out_u64(days);
        cmd_out("d ");
        out_u64(hours);
        cmd_out("h ");
        out_u64(minutes);
        cmd_out("m");
    } else if (hours) {
        out_u64(hours);
        cmd_out("h ");
        out_u64(minutes);
        cmd_out("m");
    } else if (minutes) {
        out_u64(minutes);
        cmd_out("m ");
        out_u64(rest);
        cmd_out("s");
    } else {
        out_u64(rest);
        cmd_out("s");
    }
    end_row();
}

static void memory_row(uint32_t ram, uint32_t free_bytes) {
    field("Memory");
    if (free_bytes > ram)
        free_bytes = ram;
    out_size(ram - free_bytes);
    cmd_out(" / ");
    out_size(ram);
    end_row();
}

/* A capacity from sys_info sel 3: 0 means the hardware does not report it. */
static void capacity_row(const char *name, int present, int32_t status, uint32_t bytes) {
    field(name);
    if (!present)
        unavailable(status);
    else if (!bytes)
        cmd_out("unknown");
    else
        out_size(bytes);
    end_row();
}

static void disk_row(void) {
    field("Disk (/)");
    fnd_volinfo_t vi;
    fnd_status status = fnd_volume_info("/", &vi);
    if (status != FND_OK) {
        unavailable(status);
        end_row();
        return;
    }
    uint64_t total = ((uint64_t)vi.total_hi << 32) | vi.total_lo;
    uint64_t free_bytes = ((uint64_t)vi.free_hi << 32) | vi.free_lo;
    if (free_bytes > total)
        free_bytes = total;
    cmd_out(format_name(vi.fs_type));
    cmd_out(", ");
    if (total) {
        out_size(free_bytes);
        cmd_out(" free of ");
        out_size(total);
    } else {
        cmd_out("no capacity");
    }
    cmd_out(" (");
    if (vi.slot == FND_VOL_NO_SLOT)
        cmd_out("-");
    else
        out_u64(vi.slot);
    cmd_out(vi.flags & FND_VOL_READ_ONLY ? ", ro)" : ", rw)");
    end_row();
}

static void display_row(void) {
    field("Display");
    uint32_t cols = 0, rows = 0;
    fnd_status status = fnd_con_size(&cols, &rows);
    if (status != FND_OK) {
        unavailable(status);
        end_row();
        return;
    }
    out_u64(cols);
    cmd_out("x");
    out_u64(rows);
    uint32_t args[4] = {0, 0, 0, 0};
    fnd_msg reply;
    if (fnd_call(fnd_console(), FND_CON_GET_DISPLAY, args, 0, 0, 0, 0, &reply) == FND_OK) {
        cmd_out(", ");
        if (reply.a0 == FND_CON_DISPLAY_8X16)
            cmd_out("8x16");
        else if (reply.a0 == FND_CON_DISPLAY_80 || reply.a0 == FND_CON_DISPLAY_40)
            cmd_out("8x8");
    }
    end_row();
}

static void keyboard_row(void) {
    field("Keyboard");
    fnd_handle console = fnd_console();
    if (!console) {
        unavailable(FND_E_BAD_HANDLE);
        end_row();
        return;
    }
    uint32_t args[4] = {0, 0, 0, 0};
    fnd_msg reply;
    fnd_status status = fnd_call(console, FND_CON_GET_LAYOUT, args, 0, 0, 0, 0, &reply);
    if (status != FND_OK)
        unavailable(status);
    else if (reply.a0 == FND_KBD_EN_US)
        cmd_out("en_US");
    else if (reply.a0 == FND_KBD_JA_JP)
        cmd_out("ja_JP");
    else {
        cmd_out("unknown (");
        out_u64(reply.a0);
        cmd_out(")");
    }
    end_row();
}

static int32_t sysinfo(uint32_t argc) {
    if (argc > 1u)
        return cmd_usage("sysinfo");
    uint32_t system[8];
    int32_t size = fnd_sys_info(FND_INFO_SYSTEM, system, FND_SYSINFO_BYTES);
    if (size < 0)
        return cmd_report("sysinfo", 0, size);

    fnd_handle console = fnd_console();
    int to_console = console && stdout_is_console();
    colored = to_console && !env_present("NO_COLOR");
    uint32_t cols = 0, rows = 0;
    logo_shown = to_console && fnd_con_size(&cols, &rows) == FND_OK &&
                 cols >= LOGO_WIDTH + 2u + INFO_WIDTH;

    field("OS");
    cmd_out("Foundation OS (kernel ABI ");
    out_u64(system[0]);
    cmd_out(".");
    out_u64(system[1]);
    cmd_out(")");
    end_row();

    field("Host");
    cmd_out("CPT32 (SRC32)");
    end_row();

    uptime_row(system[2]);

    field("Processes");
    out_u64(system[5]);
    end_row();

    memory_row(system[3], system[4]);

    uint32_t memory[4];
    int memory_ok = fnd_sys_info(FND_INFO_MEMORY, memory, FND_MEMINFO_BYTES) >= 0;
    capacity_row("VRAM", memory_ok, memory_ok ? FND_OK : FND_E_UNSUPPORTED, memory_ok ? memory[1] : 0);
    capacity_row("PCMRAM", memory_ok, memory_ok ? FND_OK : FND_E_UNSUPPORTED, memory_ok ? memory[2] : 0);

    disk_row();
    display_row();
    keyboard_row();
    return FND_OK;
}

CMD_MAIN(sysinfo)
