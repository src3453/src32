#ifndef FOUNDATION_FND_H
#define FOUNDATION_FND_H
/* The part of libfnd that libgl uses, for Linux (musl). The real header of
 * foundation/include is shadowed so libgl and <foundation/vpu.h> compile
 * unchanged: fnd_call is emulated over /dev/vpu in fnd_linux.c. */
#include <stdint.h>

#include <foundation/api.h>
#include <foundation/ipc.h>

#ifndef FND_FOREVER
#define FND_FOREVER 0xFFFFFFFFu
#endif
typedef int32_t fnd_status;
typedef uint32_t fnd_handle;

fnd_status fnd_file_open(const char *path, uint32_t flags, uint32_t mode, fnd_handle *out);
fnd_status fnd_close(fnd_handle h);
fnd_handle fnd_console(void);
void *fnd_mem_alloc(uint32_t size);
void fnd_mem_free(void *p);
fnd_status fnd_call(fnd_handle h, uint32_t op, const uint32_t args[4], const void *data, uint32_t len,
                    void *rep_data, uint32_t rep_cap, fnd_msg *reply);

#endif
