// Narrowing down the C++ runtime: each case on its own (argv[1] = 1..4).
#include <cstdio>
#include <cstdlib>
struct G { const char *n; ~G() { printf("dtor %s\n", n); } };
__attribute__((noinline)) static void thr(int x) { if (x) throw x; }
__attribute__((noinline)) static void thr_g(int x) { G g{"in thr_g"}; if (x) throw x; }
int main(int argc, char **argv)
{
    int c = argc > 1 ? atoi(argv[1]) : 1;
    try {
        if (c == 1) thr(7);                       // plain throw/catch, no cleanups
        if (c == 2) thr_g(7);                     // one cleanup then catch
        if (c == 3) { G g{"in main"}; thr(7); }   // cleanup in the catching frame
    } catch (int v) {
        printf("case %d caught %d\n", c, v);
        return 0;
    }
    printf("case %d: not thrown\n", c);
    return 1;
}
