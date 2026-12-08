/* diskinfo [-u] [path...] (doc/spec_Foundation_shell.md §10.3): the format,
 * IDC slot, flags and capacity of the volume that contains each path
 * (FS_VOLUME_INFO, doc/spec_Foundation_API.md §6.3, §10.3).
 *
 * Sizes come from fnd_volume_info as byte counts; the FS2 and DSFS services
 * report the data area only, so metadata and the boot area are not included.
 * A virtual volume has no capacity and is shown as such. Sizes use the
 * largest 1024-based unit (B, KiB, MiB, ...) with at most one decimal;
 * -u turns that off and prints exact bytes. */
#include "cmd.h"

#define USAGE "diskinfo [-u] [path...]"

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

/* With units: the largest 1024-based unit, rounded to one decimal and
 * omitting .0. Without (-u): exact bytes. The exponent guard keeps the
 * divisor from overflowing near 64-bit values. */
static void out_size(uint64_t value, int human) {
    static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    uint32_t unit = 0;
    uint64_t divisor = 1u;
    if (!human) {
        out_u64(value);
        cmd_out(" bytes");
        return;
    }
    while (unit + 1u < sizeof units / sizeof units[0] && divisor <= value / 1024u) {
        divisor *= 1024u;
        ++unit;
    }
    uint64_t whole = value / divisor;
    if (unit == 0) {
        out_u64(whole);
        cmd_out(" B");
        return;
    }
    uint64_t tenths = (value % divisor * 10u + divisor / 2u) / divisor;
    if (tenths == 10u) {
        tenths = 0;
        if (++whole == 1024u && unit + 1u < sizeof units / sizeof units[0]) {
            whole = 1;
            ++unit;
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

static int32_t show(const char *path, int human) {
    fnd_volinfo_t vi;
    fnd_status status = fnd_volume_info(path, &vi);
    if (status != FND_OK)
        return cmd_report("diskinfo", path, status);
    uint64_t total = ((uint64_t)vi.total_hi << 32) | vi.total_lo;
    uint64_t free = ((uint64_t)vi.free_hi << 32) | vi.free_lo;
    if (free > total)
        free = total;
    cmd_out(path);
    cmd_out(":\n");
    cmd_out("  format: ");
    cmd_out(format_name(vi.fs_type));
    cmd_out("\n  slot: ");
    if (vi.slot == FND_VOL_NO_SLOT)
        cmd_out("-");
    else
        out_u64(vi.slot);
    cmd_out("\n  flags: ");
    cmd_out(vi.flags & FND_VOL_READ_ONLY ? "ro" : "rw");
    cmd_out("\n");
    if (total == 0) {
        cmd_out("  capacity: none\n");
    } else {
        cmd_out("  total: ");
        out_size(total, human);
        cmd_out("\n  used: ");
        out_size(total - free, human);
        cmd_out("\n  free: ");
        out_size(free, human);
        cmd_out("\n");
    }
    return FND_OK;
}

static int32_t diskinfo(uint32_t argc) {
    uint32_t first = 1;
    int human = 1;
    for (; first < argc; ++first) {
        const char *arg = fnd_argv(first);
        if (arg[0] != '-' || !arg[1])
            break;
        if (arg[1] == '-' && !arg[2]) {
            ++first;
            break;
        }
        if (arg[1] != 'u' || arg[2])
            return cmd_usage(USAGE);
        human = 0;
    }
    if (first >= argc)
        return show(".", human);
    int32_t result = FND_OK;
    for (uint32_t i = first; i < argc; ++i) {
        if (i > first)
            cmd_out("\n");
        int32_t code = show(fnd_argv(i), human);
        if (code != FND_OK && result == FND_OK)
            result = code;
    }
    return result;
}

CMD_MAIN(diskinfo)