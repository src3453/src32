/* ls [DIR]: names and sizes, with the Foundation API. */
#include <stdio.h>
#include <foundation/fnd.h>

static fnd_dirent_t entry; /* about 1 KiB: keep it off the stack */

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : ".";
    fnd_handle dir;
    fnd_status status = fnd_dir_open(path, &dir);
    if (status != FND_OK) {
        fprintf(stderr, "ls: %s: %s\n", path, fnd_strerror(status));
        return 1;
    }
    while ((status = fnd_dir_next(dir, &entry)) == FND_OK)
        printf("%10u %s\n", (unsigned)entry.stat.size_lo, entry.name);
    fnd_close(dir);
    return status == FND_END ? 0 : 1;
}
