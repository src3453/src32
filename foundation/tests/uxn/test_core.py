"""Host tests execute the same C core included by the WAX command."""
import ctypes
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

CLANG = os.environ.get('CC') or shutil.which('clang') or 'C:/Program Files/AMD/ROCm/6.4/bin/clang.exe'

class CoreTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='uxn-core-')
        cls.addClassCleanup(cls.temp.cleanup)
        lib = Path(cls.temp.name) / ('uxn.dll' if os.name == 'nt' else 'uxn.so')
        names = ['test_literals_and_stack', 'test_arithmetic', 'test_shifts', 'test_memory',
                 'test_control_flow', 'test_devices_and_wrap', 'test_modes']
        command = [CLANG, '-shared', '-O2', '-std=c99', '-Wall', '-Wextra',
                   str(Path(__file__).with_name('core.c')), '-o', str(lib)]
        if os.name == 'nt':
            for name in names:
                command += ['-Xlinker', '/export:' + name]
        else:
            command += ['-fPIC']
        subprocess.run(command, check=True, capture_output=True, text=True,
                       encoding='utf-8', errors='replace')
        cls.lib = ctypes.CDLL(str(lib))
        if os.name == 'nt':
            import _ctypes
            cls.addClassCleanup(_ctypes.FreeLibrary, cls.lib._handle)

    def test_literals_and_stack(self):
        self.assertEqual(self.lib.test_literals_and_stack(), 0, 'failing core.c line')

    def test_arithmetic(self):
        self.assertEqual(self.lib.test_arithmetic(), 0, 'failing core.c line')

    def test_shifts(self):
        self.assertEqual(self.lib.test_shifts(), 0, 'failing core.c line')

    def test_memory(self):
        self.assertEqual(self.lib.test_memory(), 0, 'failing core.c line')

    def test_control_flow(self):
        self.assertEqual(self.lib.test_control_flow(), 0, 'failing core.c line')

    def test_devices_and_wrap(self):
        self.assertEqual(self.lib.test_devices_and_wrap(), 0, 'failing core.c line')

    def test_modes(self):
        self.assertEqual(self.lib.test_modes(), 0, 'failing core.c line')
