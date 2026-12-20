
int ext_counter = 41;
int ext_add(int a, int b) { return a + b; }
static int mul(int a, int b) { return a * b; }
int (*ext_fn)(int, int) = mul;
const char ext_text[] = "pic";
