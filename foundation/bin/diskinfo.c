/* diskinfo [path...] (doc/spec_Foundation_shell.md §10.3): the format,
 * IDC slot, flags and capacity of the volume that contains each path
 * (FS_VOLUME_INFO, doc/spec_Foundation_API.md §6.3, §10.3).
 *
 * Sizes come from fnd_volume_info as byte counts; the FS2 and DSFS services
 * report the data area only, so metadata and the boot area are not included.
 * A virtual volume has no capacity and is shown as such. */
#include "cmd.h"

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

static int32_t show(const char *path) {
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
        out_u64(total);
        cmd_out(" bytes\n  used: ");
        out_u64(total - free);
        cmd_out(" bytes\n  free: ");
        out_u64(free);
        cmd_out(" bytes\n");
    }
    return FND_OK;
}

static int32_t diskinfo(uint32_t argc) {
    if (argc == 1u)
        return show(".");
    int32_t result = FND_OK;
    for (uint32_t i = 1; i < argc; ++i) {
        if (i > 1u)
            cmd_out("\n");
        int32_t code = show(fnd_argv(i));
        if (code != FND_OK && result == FND_OK)
            result = code;
    }
    return result;
}

CMD_MAIN(diskinfo)