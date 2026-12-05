/* /bin/stbtest.wax: runs cases.c through libstb and compares with the host. */
#include <foundation/fnd.h>
#include <foundation/libstb.h>

#include "fixtures.h"
#include "cases.c"
#include "expected.h"

static int next, failures;
static char line[96];

/* The expected tables hold addresses, which is fine in a WAX. */
void emit(const char *name, const void *data, uint32_t length, int kind) {
    int index = next++;
    int bad = index >= EXPECTED_COUNT || *expected[index].length != length;
    const uint8_t *got = (const uint8_t *)data, *want = bad ? 0 : expected[index].data;
    uint32_t where = 0;
    if (!bad && kind == NEAR_S16) {
        for (uint32_t i = 0; i + 1 < length && !bad; i += 2) {
            int a = (int16_t)(got[i] << 8 | got[i + 1]), b = (int16_t)(want[i] << 8 | want[i + 1]);
            if (a - b > 4 || b - a > 4)
                bad = 1, where = i;
        }
    } else {
        for (uint32_t i = 0; i < length && !bad; ++i) {
            int difference = got[i] - want[i], limit = kind == NEAR_BYTES ? 1 : 0;
            if (difference > limit || difference < -limit)
                bad = 1, where = i;
        }
    }
    if (bad && failures++ < 8) {
        stbsp_snprintf(line, sizeof line, "FAIL %d %s at %u (%u bytes)\n", index, name, where, length);
        fnd_con_write(line);
    }
}

int main(void) {
    if (fnd_init() != FND_OK)
        return 1;
    run_cases();
    stbsp_snprintf(line, sizeof line, "STB %s %d/%d\n", !failures && next == EXPECTED_COUNT ? "PASS" : "FAIL",
                   next - failures, EXPECTED_COUNT);
    fnd_con_write(line);
    return failures != 0;
}
