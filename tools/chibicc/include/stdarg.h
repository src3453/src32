// Variable arguments for SRC32: they are on the stack after the named
// arguments, each aligned to its type (at most 8 bytes) and padded to a word.
#ifndef __STDARG_H
#define __STDARG_H

typedef char *va_list;

#define va_start(ap, last) ((ap) = __va_area__)
#define va_end(ap) ((void)0)
#define va_copy(dest, src) ((dest) = (src))

static inline char *__va_next(char **ap, unsigned size, unsigned align) {
  unsigned p = (unsigned)*ap;
  if (align > 4)
    p = (p + 7) & ~7u;
  *ap = (char *)(p + ((size + 3) & ~3u));
  return (char *)p;
}

#define va_arg(ap, ty) (*(ty *)__va_next(&(ap), sizeof(ty), _Alignof(ty)))

#define __GNUC_VA_LIST 1
typedef va_list __gnuc_va_list;

#endif
