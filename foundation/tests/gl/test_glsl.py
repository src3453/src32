"""The GLSL ES 1.00 compiler of libgl (foundation/lib/gl/glsl*.c) on the host.

The compiler is freestanding, so it is built with the host C compiler. Each
test links a program, checks it with the assembler's SHADER_UPLOAD rules
(tools/vpu/vpuasm.py) and runs it in a small VSI interpreter.

Run python -m unittest discover -s foundation/tests/gl -p "test_glsl.py" -v.
"""
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LIB = ROOT / 'foundation/lib/gl'
sys.path.insert(0, str(ROOT / 'tools/vpu'))
import vpuasm  # noqa: E402

CC = os.environ.get('CC') or shutil.which('cc')

VS = '''attribute vec4 position;
varying vec4 data;
attribute vec4 input0;
void main() { data = input0; gl_Position = position; }
'''


def f32(x):
    try:
        return struct.unpack('>f', struct.pack('>f', x))[0]
    except OverflowError:
        return math.copysign(math.inf, x)


def flush(x):
    return math.copysign(0.0, x) if x != 0 and abs(x) < 2 ** -126 else x


def rcp(x):
    return math.copysign(math.inf, x) if x == 0 else f32(1 / x)


def interpret(words, constants, inputs, texture=None):
    """Runs a straight-line program. Returns (outputs, killed)."""
    temps = [[0.0] * 4 for _ in range(16)]
    outs = [[0.0] * 4 for _ in range(9)]

    def read(word):
        bank, index, swz = word >> 30, word >> 22 & 255, word >> 14 & 255
        reg = {0: inputs, 1: constants, 2: temps}[bank][index]
        v = [reg[swz >> (6 - 2 * i) & 3] for i in range(4)]
        if word & 1 << 12:
            v = [abs(x) for x in v]
        if word & 1 << 13:
            v = [-x for x in v]
        return v

    for i in range(0, len(words), 4):
        w0 = words[i]
        op, bank, index = w0 >> 24, w0 >> 22 & 3, w0 >> 14 & 255
        a = read(words[i + 1]) if op not in (0, 0x3F) else None
        b = read(words[i + 2]) if op in (2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0x12) else None
        c = read(words[i + 3]) if op in (4, 11) else None
        if op == 0x21:
            if any(x < 0 for x in a):
                return outs, True
            continue
        if op == 1:
            r = a
        elif op == 2:
            r = [x + y for x, y in zip(a, b)]
        elif op == 3:
            r = [x * y for x, y in zip(a, b)]
        elif op == 4:
            r = [f32(x * y) + z for x, y, z in zip(a, b, c)]
        elif op in (5, 6):
            r = [sum(f32(x * y) for x, y in list(zip(a, b))[:3 if op == 5 else 4])] * 4
        elif op == 7:
            r = [min(x, y) for x, y in zip(a, b)]
        elif op == 8:
            r = [max(x, y) for x, y in zip(a, b)]
        elif op == 9:
            r = [1.0 if x < y else 0.0 for x, y in zip(a, b)]
        elif op == 10:
            r = [1.0 if x >= y else 0.0 for x, y in zip(a, b)]
        elif op == 11:
            r = [y if x < 0 else z for x, y, z in zip(a, b, c)]
        elif op == 0x0C:
            r = [x - math.floor(x) for x in a]
        elif op == 0x0D:
            r = [float(math.floor(x)) for x in a]
        elif op == 0x0E:
            r = [rcp(a[0])] * 4
        elif op == 0x0F:
            r = [rcp(math.sqrt(abs(a[0])))] * 4
        elif op == 0x10:
            r = [2.0 ** min(a[0], 127.0) if a[0] > -126 else 0.0] * 4
        elif op == 0x11:
            r = [math.log2(abs(a[0])) if a[0] else -math.inf] * 4
        elif op == 0x12:
            base = words[i + 1] >> 22 & 255
            r = constants[max(0, min(255, base + math.floor(b[0])))]
        elif op == 0x20:
            r = texture(a[0], a[1])
        else:
            raise AssertionError(f'opcode {op:#x}')
        target = temps[index] if bank == 2 else outs[index]
        for lane in range(4):
            if w0 >> (13 - lane) & 1:
                value = flush(f32(r[lane]))
                target[lane] = value
    return outs, False


class Program:
    def __init__(self, text):
        self.code, self.constants, self.uniforms, self.attribs = [None, None], [[], []], {}, {}
        for line in text.splitlines():
            key, *f = line.split()
            if key == 'code':
                self.code[int(f[0])] = (int(f[1]), [int(x) for x in f[3:]])
            elif key == 'const':
                self.constants[int(f[0])].append([float(x) for x in f[2:]])
            elif key == 'uniform':
                self.uniforms[f[0]] = tuple(map(int, f[1:]))
            elif key == 'attrib':
                self.attribs[f[0]] = int(f[1])
            elif key == 'adjust':
                self.adjust = int(f[0])
            elif key == 'origin':
                self.origin = int(f[0])
        for bank in self.constants:
            bank.extend([[0.0] * 4 for _ in range(256 - len(bank))])
        # An identity viewport adjustment.
        self.constants[0][self.adjust] = [1.0, 1.0, 1.0, 1.0]

    def set(self, name, *registers):
        vs, fs, _ = self.uniforms[name]
        for bank, first in ((0, vs), (1, fs)):
            if first >= 0:
                for i, reg in enumerate(registers):
                    self.constants[bank][first + i] = (list(map(float, reg)) + [0.0] * 4)[:4]

    def vertex(self, attributes):
        inputs = [[0.0, 0.0, 0.0, 1.0] for _ in range(16)]
        for name, v in attributes.items():
            at = self.attribs[name]
            inputs[at] = (list(map(float, v)) + [0.0, 0.0, 0.0, 1.0][len(v):])[:4]
        return interpret(self.code[0][1], self.constants[0], inputs)[0]

    def fragment(self, varyings=(), texture=None, coord=(0.5, 0.5, 0.0, 1.0)):
        inputs = [list(coord)] + [list(v) for v in varyings] + [[0.0] * 4] * 8
        outs, killed = interpret(self.code[1][1], self.constants[1], inputs, texture)
        return None if killed else outs[0]


@unittest.skipUnless(CC, 'a host C compiler is required')
class GlslTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='glsl-host-')
        cls.work = Path(cls.temp.name)
        cls.tool = cls.work / 'glsl_host'
        subprocess.run([CC, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(LIB),
                        str(HERE / 'glsl_host.c'), str(LIB / 'glsl_parse.c'), str(LIB / 'glsl_gen.c'),
                        str(LIB / 'glsl_link.c'), '-o', str(cls.tool)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_tool(self, vs, fs, *flags):
        (self.work / 'v.glsl').write_text(vs)
        (self.work / 'f.glsl').write_text(fs)
        return subprocess.run([str(self.tool), str(self.work / 'v.glsl'), str(self.work / 'f.glsl'), *flags],
                              capture_output=True, text=True, timeout=60)

    def link(self, fs, vs=VS, *flags):
        result = self.run_tool(vs, fs, *flags)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        program = Program(result.stdout)
        for stage, (isa, words) in enumerate(program.code):
            vpuasm.check(stage | isa << 8, words)
        return program

    def evaluate(self, body, data=(0, 0, 0, 0), head=''):
        """gl_FragColor after body, with data in the varying."""
        program = self.link('precision mediump float;\nvarying vec4 data;\n' + head +
                            'void main() {\n' + body + '\n}\n')
        return program.fragment([data])

    def assertClose(self, actual, expected, delta=2e-3):
        self.assertIsNotNone(actual)
        for a, e in zip(actual, expected):
            self.assertAlmostEqual(a, e, delta=delta, msg=f'{actual} != {expected}')

    def test_swizzle_constructors_and_arithmetic(self):
        self.assertClose(self.evaluate('vec3 v = data.zyx; v.xz = v.zx * 2.0; gl_FragColor = vec4(v, 1.0);',
                                       (1, 2, 3, 4)), (2, 2, 6, 1))
        self.assertClose(self.evaluate('gl_FragColor = vec4(data.xy + 1.0, data.zw / vec2(2.0, data.x));',
                                       (2, 3, 4, 5)), (3, 4, 2, 2.5))
        self.assertClose(self.evaluate('float x = data.x; x += 2.0; x *= x; x++; gl_FragColor = vec4(x, -x, 2.0 - x, 0.5);',
                                       (1,  0, 0, 0)), (10, -10, -8, 0.5))

    def test_functions(self):
        for x in (-3.0, -1.2, -0.4, 0.0, 0.3, 1.0, 2.5, 5.7, 12.0):
            self.assertClose(self.evaluate('gl_FragColor = vec4(sin(data.x), cos(data.x), fract(data.x), sign(data.x));',
                                           (x, 0, 0, 0)),
                             (math.sin(x), math.cos(x), x - math.floor(x), (x > 0) - (x < 0)))
        self.assertClose(self.evaluate('gl_FragColor = vec4(sqrt(data.x), pow(data.x, 3.0), exp(data.y), log(data.x));',
                                       (4, 1, 0, 0)), (2, 64, math.e, math.log(4)), 2e-2)
        self.assertClose(self.evaluate('gl_FragColor = vec4(sqrt(data.x), mod(data.y, 3.0), ceil(data.z), floor(data.z));',
                                       (0, 7.5, 1.25, 0)), (0, 1.5, 2, 1))
        for y, x in ((1, 1), (1, -2), (-3, -1), (-1, 4), (0, -1), (5, 0.1)):
            self.assertClose(self.evaluate('gl_FragColor = vec4(atan(data.y, data.x), atan(data.y / data.x), 0.0, 0.0);',
                                           (x, y, 0, 0)), (math.atan2(y, x), math.atan(y / x)))
        for v in (-0.9, -0.2, 0.5, 0.99):
            self.assertClose(self.evaluate('gl_FragColor = vec4(asin(data.x), acos(data.x), tan(data.x), 0.0);',
                                           (v, 0, 0, 0)), (math.asin(v), math.acos(v), math.tan(v)))
        self.assertClose(self.evaluate('gl_FragColor = vec4(clamp(data.x, 0.0, 1.0), mix(2.0, 4.0, data.y), '
                                       'step(0.5, data.y), smoothstep(0.0, 1.0, data.y));', (3, 0.25, 0, 0)),
                         (1, 2.5, 0, 0.15625))
        self.assertClose(self.evaluate('vec3 n = normalize(data.xyz); gl_FragColor = vec4(n, length(data.xyz));',
                                       (0, 3, 4, 0)), (0, 0.6, 0.8, 5))
        self.assertClose(self.evaluate('gl_FragColor = vec4(cross(data.xyz, vec3(0.0, 0.0, 1.0)), dot(data.xyz, data.xyz));',
                                       (1, 2, 3, 0)), (2, -1, 0, 14))
        self.assertClose(self.evaluate('vec3 r = reflect(data.xyz, vec3(0.0, 1.0, 0.0)); gl_FragColor = vec4(r, 1.0);',
                                       (1, -1, 0, 0)), (1, 1, 0, 1))
        self.assertClose(self.evaluate('gl_FragColor = vec4(float(any(lessThan(data.xy, vec2(1.5)))), '
                                       'float(all(equal(data.xy, data.xy))), float(int(data.z)), float(5 / 2));',
                                       (1, 2, -2.7, 0)), (1, 1, -2, 2))

    def test_control_flow(self):
        body = '''float r = 0.0;
        if (data.x > 0.5) { r = 1.0; if (data.y > 0.5) r = 2.0; }
        else if (data.y > 0.5) r = 3.0;
        else r = 4.0;
        gl_FragColor = vec4(r);'''
        for x, y, expected in ((1, 0, 1), (1, 1, 2), (0, 1, 3), (0, 0, 4)):
            self.assertClose(self.evaluate(body, (x, y, 0, 0)), [expected] * 4)
        loop = '''float sum = 0.0;
        for (int i = 0; i < 10; i++) {
            if (float(i) >= data.x) break;
            if (i == 2) continue;
            sum += float(i);
        }
        gl_FragColor = vec4(sum);'''
        for limit, expected in ((0, 0), (2, 1), (5, 8), (100, 43)):
            self.assertClose(self.evaluate(loop, (limit, 0, 0, 0)), [expected] * 4)
        self.assertClose(self.evaluate('gl_FragColor = vec4(data.x > 0.0 && data.y > 0.0 ? 1.0 : 2.0);', (1, -1, 0, 0)),
                         [2] * 4)

    def test_user_functions(self):
        head = '''float pick(float x) { if (x > 0.0) return x * 2.0; return -x; }
        void split(vec2 v, out float a, inout float b) { a = v.x; b += v.y; }
        '''
        body = 'float a; float b = 10.0; split(data.zw, a, b); gl_FragColor = vec4(pick(data.x), pick(data.y), a, b);'
        self.assertClose(self.evaluate(body, (3, -4, 5, 6), head), (6, 4, 5, 16))

    def test_components_share_temporaries(self):
        # 24 live scalars and some vectors: more than 16 registers unless packed.
        n = 24
        body = ''.join(f'float a{i} = data.x * {i + 1}.0 + data.y;\n' for i in range(n))
        body += 'vec2 p = data.zw * 3.0; vec3 q = data.wzy + 1.0;\n'
        body += 'float sum = 0.0;\n' + ''.join(f'sum += a{i} * {1 + i % 3}.0;\n' for i in reversed(range(n)))
        body += 'gl_FragColor = vec4(sum, p.yx, q.z);'
        total = sum((2 * (i + 1) + 3) * (1 + i % 3) for i in range(n))
        self.assertClose(self.evaluate(body, (2, 3, 4, 5)), (total, 15, 12, 4), 1e-2)

    def test_discard(self):
        program = self.link('precision mediump float; varying vec4 data;\n'
                            'void main() { if (data.x < 0.5) discard; gl_FragColor = data; }')
        self.assertIsNone(program.fragment([(0.25, 0, 0, 1)]))
        self.assertClose(program.fragment([(0.75, 0, 0, 1)]), (0.75, 0, 0, 1))

    def test_matrices_uniforms_and_arrays(self):
        vs = '''attribute vec3 position;
        attribute vec4 input0;
        uniform mat4 transform;
        uniform vec3 offsets[3];
        varying vec4 data;
        void main() {
            mat3 m = mat3(transform);
            vec3 sum = vec3(0.0);
            for (int i = 0; i < 3; ++i) sum += offsets[i];
            data = vec4(m * input0.xyz + sum, (transform * vec4(1.0)).x);
            gl_Position = transform * vec4(position, 1.0);
        }'''
        program = self.link('precision mediump float; varying vec4 data; void main() { gl_FragColor = data; }', vs)
        # Columns: the matrix scales by 2, 3, 4 and translates by (10, 20, 30).
        program.set('transform', (2, 0, 0, 0), (0, 3, 0, 0), (0, 0, 4, 0), (10, 20, 30, 1))
        program.set('offsets', (1, 0, 0), (0, 1, 0), (0, 0, 1))
        outs = program.vertex({'position': (1, 1, 1), 'input0': (1, 2, 3, 0)})
        self.assertClose(outs[0], (12, 23, 34, 1))
        self.assertClose(outs[1], (3, 7, 13, 12))

    def test_uniform_array_by_variable_index_needs_vsi2(self):
        vs = '''attribute vec4 position; attribute float index; uniform vec4 colors[4]; varying vec4 data;
        void main() { data = colors[int(index)]; gl_Position = position; }'''
        fs = 'precision mediump float; varying vec4 data; void main() { gl_FragColor = data; }'
        program = self.link(fs, vs)
        self.assertEqual(program.code[0][0], 1)
        program.set('colors', (1, 0, 0, 1), (0, 1, 0, 1), (0, 0, 1, 1), (1, 1, 1, 1))
        self.assertClose(program.vertex({'index': (2,)})[1], (0, 0, 1, 1))
        result = self.run_tool(vs, fs, '--vsi1')
        self.assertIn('needs VSIv2', result.stdout)

    def test_texture_fragcoord_and_preprocessor(self):
        program = self.link('''#version 100
        #ifdef GL_ES
        precision mediump float;
        #endif
        #define SCALE 0.5
        #if 0
        this is not compiled
        #endif
        uniform sampler2D image;
        varying vec4 data;
        void main() { gl_FragColor = texture2D(image, data.xy) * SCALE + vec4(gl_FragCoord.xy, 0.0, 0.0); }''')
        self.assertEqual(program.uniforms['image'][2], 0)
        program.constants[1][program.origin] = [10.0, 100.0, 0.0, 0.0]
        out = program.fragment([(0.25, 0.75, 0, 0)], texture=lambda u, v: [u, v, 1.0, 1.0], coord=(2.5, 3.5, 0, 1))
        self.assertClose(out, (0.125 + 12.5, 0.375 + 96.5, 0.5, 0.5))

    def test_errors_name_the_line(self):
        fs = 'precision mediump float; void main() { gl_FragColor = vec4(1.0); }'
        cases = {
            'attribute vec4 p;\nvoid main() {\n gl_Position = q; }': "0:3: 'q' : undeclared identifier",
            'void main() {\n float x = 1; gl_Position = vec4(x); }': '0:2:',
            'void main() {\n vec3 v; gl_Position = v; }': 'assignment types',
            'void main() { while (true) {} }': 'only for loops',
            'uniform float n;\nvoid main() {\n for (int i = 0; float(i) < n; i++) {} }': 'loop condition must be constant',
            'void f(); void main() { gl_Position = vec4(0.0) }': 'expected',
        }
        for vs, message in cases.items():
            result = self.run_tool(vs, fs)
            self.assertEqual(result.returncode, 1, vs)
            self.assertIn(message, result.stdout, vs)
        result = self.run_tool('attribute vec4 p; void main() { gl_Position = p; }',
                               'precision mediump float; varying vec2 uv; void main() { gl_FragColor = uv.xyxy; }')
        self.assertIn('does not declare this varying', result.stdout)


if __name__ == '__main__':
    unittest.main()
