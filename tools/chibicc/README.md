# chibicc for SRC32

[chibicc](https://github.com/rui314/chibicc) by Rui Ueyama (MIT, see `LICENSE`)
with an SRC32 code generator (`codegen.c`) and a linker of relocatable objects
(`link.c`). It is `/bin/cc` of Foundation ([doc/spec_Foundation_cc.md](../../doc/spec_Foundation_cc.md))
and, through `cc.py`, a host compiler for bare-metal images:

    python tools/chibicc/cc.py main.c other.c -o program.bin

`UPSTREAM.md` records the origin and the changes. The sources are C that both a
host compiler and chibicc's Foundation build (llvm-src32) accept.
