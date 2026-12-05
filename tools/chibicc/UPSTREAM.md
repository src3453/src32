# Upstream

- Project: chibicc, https://github.com/rui314/chibicc
- Commit: `90d1f7f199cc55b13c7fdb5839d1409806633fdb`
- License: MIT, Copyright (c) 2019 Rui Ueyama (`LICENSE`)

## Changes for SRC32

- `codegen.c` is new: SRC32 instead of x86-64, written through `emit.c`.
- `emit.c`, `link.c`, `cc.py`, `rt/int64.c` are new.
- `main.c` is rewritten: no external assembler or linker; the Foundation driver
  spawns `/bin/cc.wax` per file and `/bin/asm.wax`.
- The target is ILP32 and big-endian (type sizes, constant evaluation wraps to
  the type's width, wide string literals are stored big-endian).
- `parse.c`: `__attribute__` after declarators is skipped; division by zero in a
  constant expression is an error.
- `tokenize.c`: no read past the end of a token when comparing.
- Small fixes so that the sources build with the host compilers and llvm-src32.
- `include/` holds the compiler headers for this target.

The upstream tests are not vendored.
