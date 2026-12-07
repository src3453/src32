"""libhtml: the HTML parser and layout engine on the host.

Run python -m unittest discover -s foundation/tests/html -v (host C compiler required; HOST_CC picks one).
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


class HostTests(unittest.TestCase):
    def test_core(self):
        cc = os.environ.get('HOST_CC') or shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
        if not cc:
            self.skipTest('host C compiler required')
        with tempfile.TemporaryDirectory(prefix='libhtml-host-') as directory:
            exe = Path(directory) / ('host.exe' if os.name == 'nt' else 'host')
            flags = []
            if os.name == 'nt' and not shutil.which('lld-link', path=str(Path(cc).parent)):
                flags = ['-fuse-ld=link']  # an LLVM install without lld: use the MSVC linker
            subprocess.run([cc, *flags, '-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-I', str(ROOT / 'foundation/include'),
                            str(HERE / 'host.c'), str(ROOT / 'foundation/lib/html/html.c'), '-o', str(exe)],
                           check=True, capture_output=True, text=True, timeout=120)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('libhtml host passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
