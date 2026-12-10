"""VPU v2 from a real C guest on src32_testbench (doc/spec_VPU.md §11).

The guest writes vertices, indices and a texture into VRAM with ordinary
big-endian stores, uploads programs assembled by vpuasm.py, and draws with
DRAW_V2. Host-side unit tests cannot show that the byte order the guest writes
is the one the VPU reads; this does.

    python -m unittest discover -s tools/vpu -p test_vpu_guest.py

Needs Clang (CLANG or PATH) and src32_testbench (SRC32_TESTBENCH or
target/release, target/debug). Without them the test is skipped.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import vpuasm  # noqa: E402

VS = """
.vs
dp4 o0.x, v0, c0
dp4 o0.y, v0, c1
mov o0.zw, c2
mov o1, v1
mov o2, v2
"""
FS_TEXTURE = """
.fs
tex r0, v1, s1
mul o0, r0, v2
"""
FS_COLOR = """
.fs vsi2 fp16
loop 1
mov o0, v2
endloop
"""

GUEST = r"""
#include <cpt32/mmio.h>
#include <cpt32/vpu.h>
#include <stdint.h>
#include "shaders.h"

#define VRAM(off) (*(volatile uint32_t *)(0x10000000u + (off)))
#define VRAM16(off) (*(volatile uint16_t *)(0x10000000u + (off)))

static uint32_t f2u(float f) { union { float f; uint32_t u; } v; v.f = f; return v.u; }

static void command(uint32_t op, uint32_t n, const uint32_t *p) {
    vpu_emit(vpu_command_word(op, n));
    for (uint32_t i = 0; i < n; i++) vpu_emit(p[i]);
}

static void upload(uint32_t id, const uint32_t *prog) {
    uint32_t count = prog[1];
    vpu_emit(vpu_command_word(VPU_SHADER_UPLOAD, 3u + count * 4u));
    vpu_emit(id);
    for (uint32_t i = 0; i < 2u + count * 4u; i++) vpu_emit(prog[i]);
}

/* stride 20: position F32x2, uv F32x2, colour U8Nx4 */
static void vertex(uint32_t base, int i, float x, float y, float u, float v, uint32_t rgba) {
    uint32_t at = base + (uint32_t)i * 20u;
    VRAM(at) = f2u(x); VRAM(at + 4) = f2u(y);
    VRAM(at + 8) = f2u(u); VRAM(at + 12) = f2u(v);
    VRAM(at + 16) = rgba;
}

int main(void) {
    if (CPT32_MMIO32(VPU_CAPS) != 0x1FFFu || CPT32_MMIO32(VPU_LIMITS) != 0x20102004u) return 1;
    upload(1, vs_words);
    upload(2, fs_texture_words);
    upload(3, fs_color_words);
    uint32_t consts[] = {VPU_STAGE_VS, 0, 3,
                         f2u(1), 0, 0, 0,  0, f2u(1), 0, 0,  0, 0, f2u(0.5f), f2u(1)};
    command(VPU_SET_CONST, 15, consts);
    uint32_t layout[] = {20, 3, 0, VPU_ATTR_F32(2), 0, 1, VPU_ATTR_F32(2), 8, 2, VPU_ATTR_U8N(4), 16};
    command(VPU_SET_ATTR_LAYOUT, 11, layout);
    /* 2x1 RGBA8888 texture: red, green */
    VRAM(0x700000) = 0xFF0000FFu;
    VRAM(0x700004) = 0x00FF00FFu;
    uint32_t tex[] = {5, 0x700000, VPU_TEXTURE_RGBA8888, 2, 1, 1};
    command(VPU_SET_TEXTURE, 6, tex);
    uint32_t sampler[] = {1, 5, VPU_SAMPLER_WRAP(VPU_WRAP_CLAMP, VPU_WRAP_CLAMP)};
    command(VPU_SET_SAMPLER, 3, sampler);
    uint32_t shaders[] = {1, 2};
    command(VPU_SET_SHADER, 2, shaders);
    /* Full-screen strip: left half red, right half green. */
    vertex(0x710000, 0, -1, 1, 0, 0, 0xFFFFFFFFu);
    vertex(0x710000, 1, 1, 1, 1, 0, 0xFFFFFFFFu);
    vertex(0x710000, 2, -1, -1, 0, 1, 0xFFFFFFFFu);
    vertex(0x710000, 3, 1, -1, 1, 1, 0xFFFFFFFFu);
    uint32_t strip[] = {0x710000, 4, VPU_NO_ID, 0, VPU_TOPOLOGY_STRIP};
    command(VPU_DRAW_V2, 5, strip);
    /* Top-left quarter, indexed U16 list, blue added with ONE+ONE. */
    vertex(0x720000, 0, -1, 1, 0, 0, 0x0000FFFFu);
    vertex(0x720000, 1, 0, 1, 0, 0, 0x0000FFFFu);
    vertex(0x720000, 2, -1, 0, 0, 0, 0x0000FFFFu);
    vertex(0x720000, 3, 0, 0, 0, 0, 0x0000FFFFu);
    static const uint16_t indices[] = {0, 1, 2, 2, 1, 3};
    for (int i = 0; i < 6; i++) VRAM16(0x730000 + 2 * i) = indices[i];
    uint32_t blend[] = {1, VPU_BLEND_EQUATION(VPU_BLEND_ONE, VPU_BLEND_ONE, VPU_BLEND_ADD),
                        VPU_BLEND_EQUATION(VPU_BLEND_ONE, VPU_BLEND_ONE, VPU_BLEND_ADD), 0};
    command(VPU_SET_BLEND, 4, blend);
    vpu_set_state(3u, 0u); /* same depth as the first draw: no Z test */
    shaders[1] = 3;
    command(VPU_SET_SHADER, 2, shaders);
    uint32_t list[] = {0x720000, 4, 0x730000, 6, VPU_TOPOLOGY_LIST};
    command(VPU_DRAW_V2, 5, list);
    /* v2.1 RGB888: the 8-bit value reaches the target without quantization. */
    uint32_t noblend[] = {0, 0, 0, 0};
    command(VPU_SET_BLEND, 4, noblend);
    vpu_set_color_depth(VPU_COLOR_RGB888);
    uint32_t flat[] = {2, 2, 0, 10, 2, 0, 2, 10, 0, 0x010203u, 255u};
    command(0x12u, 11, flat);
    vpu_wait_idle();
    if (CPT32_MMIO32(VPU_STATUS) & 0x38u) return 2;
    return 42;
}
"""


def _find_testbench():
    env = os.environ.get('SRC32_TESTBENCH')
    if env:
        return Path(env)
    suffix = '.exe' if os.name == 'nt' else ''
    for profile in ('release', 'debug'):
        path = ROOT / 'target' / profile / ('src32_testbench' + suffix)
        if path.is_file():
            return path
    return None


def _c_array(name, text):
    stage, words = vpuasm.assemble(text)
    values = ', '.join(f'0x{w:08X}u' for w in [stage, len(words) // 4] + words)
    return f'static const uint32_t {name}[] = {{{values}}};\n'


class VpuGuestTests(unittest.TestCase):
    def test_draw_v2_from_a_c_guest(self):
        clang = os.environ.get('CLANG') or shutil.which('clang')
        harness = _find_testbench()
        if not clang or not harness or not harness.is_file():
            self.skipTest('needs Clang and src32_testbench')
        with tempfile.TemporaryDirectory(prefix='vpu-v2-') as tmp:
            work = Path(tmp)
            (work / 'shaders.h').write_text(
                '#include <stdint.h>\n' + _c_array('vs_words', VS) + _c_array('fs_texture_words', FS_TEXTURE)
                + _c_array('fs_color_words', FS_COLOR), encoding='utf-8')
            (work / 'guest.c').write_text(GUEST, encoding='utf-8')
            image = work / 'guest.wax'
            subprocess.run([sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'), '--clang', clang,
                            str(work / 'guest.c'), str(ROOT / 'sdk/cpt32/src/vpu.c'),
                            '-I', str(ROOT / 'sdk/cpt32/include'), '-I', str(work), '-O1', '-o', str(image)],
                           check=True, capture_output=True, text=True, timeout=300)
            pixels = {(40, 40): 0xFF00FF, (120, 100): 0xFF00FF, (40, 200): 0xFF0000,
                      (280, 40): 0x00FF00, (280, 200): 0x00FF00, (200, 40): 0x00FF00,
                      (3, 3): 0x010203}
            command = [str(harness), str(image), '42', '--frames', '4']
            for (x, y), rgb in pixels.items():
                command += ['--expect-pixel', f'{x}:{y}={rgb:#08x}']
            result = subprocess.run(command, cwd=work, capture_output=True, text=True, timeout=300)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('PASS:', result.stdout)


if __name__ == '__main__':
    unittest.main()
