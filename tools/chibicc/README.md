# chibicc for SRC32

[chibicc](https://github.com/rui314/chibicc) by Rui Ueyama (MIT, see `LICENSE`)
with an SRC32 code generator (`codegen.c`), its output as assembly or directly as
relocatable objects (`emit.c`) and a linker of those objects (`link.c`). It is `/bin/cc` of Foundation ([doc/spec_Foundation_cc.md](../../doc/spec_Foundation_cc.md))
and, through `cc.py`, a host compiler for bare-metal images:

    python tools/chibicc/cc.py main.c other.c -o program.bin

The objects of `-c` must stay identical to what `tools/asm/asm.py` makes of the
assembly of `-S`; `python -m unittest discover -s tools/chibicc` checks it.

`UPSTREAM.md` records the origin and the changes. The sources are C that both a
host compiler and chibicc's Foundation build (llvm-src32) accept.
