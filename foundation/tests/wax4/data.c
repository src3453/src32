/* Four small WALs with data (D = 1..4): more than v3's regions could hold. */
#define JOIN(a, b) a##b
#define NAME(a, b) JOIN(a, b)
static int value = D * 10;
static int *where = &value;
int NAME(d, D)(void) { return (*where)++; }
