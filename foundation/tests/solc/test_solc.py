"""/bin/solc and /bin/asm (tools/solc-rs) compile on Foundation itself.

Builds Foundation and the two commands, boots it with a sol source on the
disk, compiles and runs the program in the shell on src32_testbench, and
compares the files written on the disk with the output of the Python tools.
Skips without a usable Rust toolchain (as tools/llvm-src32/cargo_src32.py).

    python -m unittest discover -s foundation/tests/solc -v

CARGO, CLANG and SRC32_TESTBENCH override executable discovery.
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
for name in ('llvm-src32', 'solc-rs', 'solc', 'asm', 'wax', 'fs2'):
    sys.path.insert(0, str(ROOT / 'tools' / name))
import cargo_src32  # noqa: E402

STOP_TICKS = 3000
FRAMES = 3100

PROGRAM = '''!include "foundation/fnd.sol"

!var total
!var i 1

fn add_all (limit) :
    while
        total i add >total
        i 1 add >i
        i limit le
    end
    total ret
;

10 add_all fnd_proc_exit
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
                            errors='replace', timeout=900, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(' '.join(command) + '\n' + result.stdout + result.stderr)
    return result.stdout


class SolcOnFoundationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        problem = cargo_src32.toolchain_problem()
        if problem:
            raise unittest.SkipTest(problem)
        cls.harness = find_testbench()
        if cls.harness is None:
            raise unittest.SkipTest('build cargo build --release --bin src32_testbench or set SRC32_TESTBENCH')
        cls.temp = tempfile.TemporaryDirectory(prefix='foundation-solc-')
        cls.work = Path(cls.temp.name).resolve()
        clang = os.environ.get('CLANG') or shutil.which('clang')
        clang_option = ['--clang', clang] if clang else []
        base, out, commands = cls.work / 'base', cls.work / 'out', cls.work / 'solc'
        build = [sys.executable, str(ROOT / 'foundation/boot/build.py')]
        options = ['--stop-ticks', str(STOP_TICKS), '--commands', 'echo', '--libs', '', *clang_option]
        run_tool([*build, str(base), *options])
        run_tool([sys.executable, str(ROOT / 'tools/solc-rs/build.py'), str(commands),
                  '--wal', str(base / 'root/lib/fnd.1.wal'), *clang_option])
        (commands / 'root/src').mkdir()
        (commands / 'root/src/hello.sol').write_text(PROGRAM, encoding='utf-8', newline='\n')
        run_tool([*build, str(out), *options, '--bin-dir', str(commands / 'bin'),
                  '--root', str(commands / 'root')])
        cls.image = out / 'foundation.wax'
        (cls.work / 'disk.img').write_bytes((out / 'foundation.img').read_bytes())
        (cls.work / 'config.yaml').write_text(
            'memory:\n  ram_mib: 16\n  vram_mib: 4\n'
            'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n',
            encoding='utf-8')
        cls.libraries = commands / 'root/lib/sol'

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def disk_file(self, path):
        target = self.work / 'extracted'
        target.unlink(missing_ok=True)
        run_tool([sys.executable, str(ROOT / 'tools/fs2/fs2.py'), 'get',
                  str(self.work / 'disk.img'), path, str(target)])
        return target.read_bytes()

    def test_compile_assemble_and_run(self):
        lines = ['cd /src\\n',
                 'solc hello.sol; ./hello.wax; echo run=$?\\n',
                 'solc hello.sol -S; asm hello.a -o two.wax; ./two.wax; echo again=$?\\n',
                 'echo "nosuchword" > bad.sol; solc bad.sol; echo bad=$?\\n']
        command = [str(self.harness), str(self.image), '42', '--cpu', 'cached',
                   '--frames', str(FRAMES), '--dump-pcg']
        for index, line in enumerate(lines):
            command += ['--type', f'{30 + 10 * index}={line}']
        output = run_tool(command, cwd=self.work).splitlines()
        rows = output[output.index('PCG SCREEN BEGIN') + 1:output.index('PCG SCREEN END')]
        screen = '\n'.join(rows)
        for expected in ('Wrote hello.wax', 'run=55', 'again=55', 'bad=1'):
            self.assertIn(expected, rows, screen)
        self.assertIn('sol compile error: bad.sol:1:1: unknown word: nosuchword', screen)
        self.assertNotIn('WARNING', screen)

        # The files written on Foundation are the Python tools' bytes.
        from sol_compiler import compile_to_src32_asm
        from test_parity import python_assemble
        host = self.work / 'host'
        shutil.copytree(self.libraries, host, dirs_exist_ok=True)
        source = host / 'hello.sol'
        asm = compile_to_src32_asm('!abi_compat "Foundation"\n' + PROGRAM, source_path=str(source))
        self.assertEqual(self.disk_file('/src/hello.a').decode(), asm)
        image = python_assemble(asm, source, True)
        self.assertEqual(self.disk_file('/src/hello.wax'), image)
        self.assertEqual(self.disk_file('/src/two.wax'), image)


if __name__ == '__main__':
    unittest.main()
