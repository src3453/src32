#ifndef _CC_ERRNO_H
#define _CC_ERRNO_H
#include <foundation/errors.h>

/* errno is the Foundation status negated (doc/spec_Foundation_API.md §3). */
extern int errno;
#define ENOENT (-FND_E_NOT_FOUND)
#define EEXIST (-FND_E_EXISTS)
#define EACCES (-FND_E_ACCESS)
#define ENOMEM (-FND_E_NO_MEMORY)
#define EINVAL (-FND_E_BAD_ARG)
#define EIO (-FND_E_IO)

#endif
