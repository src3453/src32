# Foundation self-host SDK (/usr/sdk)

Build SRC32 programs on Foundation itself.

    include/    headers: C library, <foundation/*.h>, <cpt32/cpu.h>
    lib/        library units (objects) that cc links, with their index
    examples/   small programs to copy and change

## Quick start

/usr/sdk is part of the system image: copy an example to your own directory.

    mkdir /work
    cd /work
    cp /usr/sdk/examples/hello.c .
    cc hello.c -o hello.wax
    ./hello.wax world

## Tools

    cc [-E|-S|-c] [-o OUT] [-I DIR] [-D NAME[=V]] [-U NAME] [-include FILE] FILE...
    asm FILE.a -o FILE.wax
    disasm [-a] [-r] [-b BASE] [-o OUT] FILE
    edit FILE

cc is chibicc with an SRC32 backend. It takes .c, .a and .o files and writes
a.wax unless -o is given.  cc -c FILE.c  makes an object once, so that cc
does not compile that file again (asm FILE.a -o FILE.o  does the same for
assembly). The libraries are already objects: what takes time is your own
code and writing the program.

## Examples

    hello.c   printf and the arguments
    wc.c      reading a file with stdio
    ls.c      the Foundation API: directories
    multi/    two source files and a header:  cc main.c vec.c -o v.wax
    sum.a     assembly:                       asm sum.a -o sum.wax

## What differs from a hosted C

- ILP32, big-endian. int, long and pointers are 32 bits.
- No scanf, no fseek/ftell. stdout is line buffered.
- float and double are computed in software (Berkeley SoftFloat).
- No VLA of huge size: the stack is 256 KiB.
- No atomics, threads or inline assembly.
- Program code is read only: do not write into it.

To see what the compiler makes:  cc -S hello.c, or disasm hello.wax.
