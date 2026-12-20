/* libunwind check without C++: walks the stack with _Unwind_Backtrace and prints the frames. */
#include <stdio.h>
#include <unwind.h>

static _Unwind_Reason_Code cb(struct _Unwind_Context *c, void *arg)
{
    int *n = arg;
    printf("frame %d ip=%08lx cfa-ish sp=%08lx lsda=%p start=%08lx\n", (*n)++, (unsigned long)_Unwind_GetIP(c),
           (unsigned long)_Unwind_GetCFA(c), _Unwind_GetLanguageSpecificData(c), (unsigned long)_Unwind_GetRegionStart(c));
    return _URC_NO_REASON;
}
__attribute__((noinline)) static void c3(void) { int n = 0; _Unwind_Reason_Code r = _Unwind_Backtrace(cb, &n); printf("backtrace rc=%d frames=%d\n", r, n); }
__attribute__((noinline)) static void c2(void) { c3(); }
__attribute__((noinline)) static void c1(void) { c2(); }
int main(void) { printf("c1=%p c2=%p c3=%p main=%p\n", (void *)c1, (void *)c2, (void *)c3, (void *)main); c1(); return 0; }
