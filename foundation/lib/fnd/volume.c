/* fnd_volume_info (doc/spec_Foundation_API.md §11.4). A file of its own,
 * not part of start.c: static users (fs, whose slot is nearly full) leave
 * it out, and the WAL "fnd" exports it. */
#include <foundation/fnd.h>

fnd_status fnd_volume_info(const char *path, fnd_volinfo_t *vi) {
    uint32_t len = 0;
    while (path[len])
        ++len;
    if (len > FND_IPC_MAX_DATA)
        return FND_E_NAME_TOO_LONG;
    fnd_volinfo_t got;
    fnd_status status = fnd_call(fnd_fs(), FND_FS_VOLUME_INFO, 0, path, len, &got, sizeof got, 0);
    if (status < 0)
        return status;
    *vi = got;
    return FND_OK;
}