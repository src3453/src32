#ifndef FOUNDATION_PIKA_SETJMP_H
#define FOUNDATION_PIKA_SETJMP_H
/* Expanded at the call site by tools/llvm-src32/backend.py. */
typedef int jmp_buf[3];
int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int value);
#endif
