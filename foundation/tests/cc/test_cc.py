"""The C toolchain of Foundation: cc, asm, disasm and /usr/sdk
(doc/spec_Foundation_cc.md).

Builds a Foundation image with the toolchain, boots it on src32_testbench,
copies SDK examples, compiles, assembles and runs them in the shell and checks
the PCG screen. Compiling on the guest is slow: it takes thousands of frames.
Long lines typed
while a command runs are cut, so the later ones wait for it.
Skips without a usable Rust toolchain (for /bin/asm.wax) or testbench.

    python -m unittest discover -s foundation/tests/cc -v

CLANG and SRC32_TESTBENCH override executable discovery.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / 'tools/llvm-src32'))
import cargo_src32  # noqa: E402

STOP_TICKS = 16000
FRAMES = 16100

# 64-bit and floating point formatting, a file and the exit status.
PROGRAM = '''#include <stdio.h>

int main(void) {
    FILE *f = fopen("out.txt", "w");
    if (!f)
        return 1;
    for (int i = 0; i < 3; ++i)
        fprintf(f, "line %d\\n", i);
    fclose(f);
    printf("[%.2f|%lld]\\n", 3.14159, -1234567890123LL);
    return 7;
}
'''


# A link error must leave neither the program nor the temporary files.
UNDEFINED = '''int missing(void);
int main(void) { return missing(); }
'''


def find_testbench():
    if os.environ.get('SRC32_TESTBENCH'):
        return Path(os.environ['SRC32_TESTBENCH'])
    suffix = '.exe' if os.name == 'nt' else ''
    for profile in ('release', 'debug'):
        candidate = ROOT / 'target' / profile / ('src32_testbench' + suffix)
        if candidate.is_file():
            return candidate
    return None


def run_tool(command, **kwargs):
    result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8',
                            errors='replace', timeout=2400, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(' '.join(command) + '\n' + result.stdout + result.stderr)
    return result.stdout


class ToolchainOnFoundationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        problem = cargo_src32.toolchain_problem()
        if problem:
            raise unittest.SkipTest(problem)
        cls.harness = find_testbench()
        if cls.harness is None:
            raise unittest.SkipTest('build cargo build --release --bin src32_testbench or set SRC32_TESTBENCH')
        cls.temp = tempfile.TemporaryDirectory(prefix='foundation-cc-')
        cls.work = Path(cls.temp.name).resolve()
        files = cls.work / 'files'
        (files / 'src').mkdir(parents=True)
        (files / 'src/f.c').write_text(PROGRAM, encoding='utf-8', newline='\n')
        (files / 'src/u.c').write_text(UNDEFINED, encoding='utf-8', newline='\n')
        clang = os.environ.get('CLANG') or shutil.which('clang')
        out = cls.work / 'out'
        run_tool([sys.executable, str(ROOT / 'foundation/boot/build.py'), str(out),
                  '--stop-ticks', str(STOP_TICKS), '--commands', 'cat,cp,echo,ls,mkdir,disasm,cc,asm',
                  '--libs', '', '--root', str(files), *(['--clang', clang] if clang else [])])
        cls.image = out / 'foundation.wax'
        (cls.work / 'disk.img').write_bytes((out / 'foundation.img').read_bytes())
        (cls.work / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 8\n'
            'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n',
            encoding='utf-8')

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_compile_assemble_and_disassemble(self):
        lines = [(30, 'mkdir /work; cd /work'),
                 (40, 'cp /usr/sdk/examples/multi/main.c .; cp /usr/sdk/examples/multi/vec.c .'),
                 (50, 'cp /usr/sdk/examples/multi/vec.h .; cp /usr/sdk/examples/sum.a .'),
                 (60, 'asm sum.a -o s.wax; ./s.wax; echo sum=$?; disasm s.wax -o d.a'),
                 (70, 'asm d.a -o d.wax; ./d.wax; echo again=$?'),
                 (80, 'cc main.c vec.c -o v.wax && ./v.wax 3 1 2'),
                 (90, 'cc /src/f.c -o f.wax; ./f.wax; echo f=$?; cat out.txt'),
                 # Objects made beforehand, by cc -c or by cc -S and asm, link like sources.
                 (3000, 'cc -c main.c && cc -S vec.c && asm vec.a -o vec.o && cc main.o vec.o -o o.wax && ./o.wax 9 8 7'),
                 (5000, 'cc /src/u.c -o u.wax; echo undef=$?; ls')]
        command = [str(self.harness), str(self.image), '42', '--cpu', 'cached',
                   '--frames', str(FRAMES), '--dump-pcg']
        for frame, line in lines:
            command += ['--type', f'{frame}={line}\\n']
        output = run_tool(command, cwd=self.work).splitlines()
        rows = output[output.index('PCG SCREEN BEGIN') + 1:output.index('PCG SCREEN END')]
        screen = '\n'.join(rows)
        for expected in ('sum=55', 'again=55', '1 2 3', '[3.14|-1234567890123]', 'f=7',
                         'line 0', 'line 2', '7 8 9', 'undefined symbol: missing', 'undef=1'):
            self.assertTrue(any(row.rstrip().endswith(expected) for row in rows),
                            f'{expected!r} missing:\n{screen}')
        listing = screen[screen.rindex('undef=1'):]
        self.assertIn('o.wax', listing, screen)
        self.assertNotIn('u.wax', listing, screen)  # neither it nor u.wax.0.a / .o


if __name__ == '__main__':
    unittest.main()
