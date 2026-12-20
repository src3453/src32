#include <signal.h>

#define ELF_NGREG 35
typedef unsigned long elf_greg_t, elf_gregset_t[ELF_NGREG];
