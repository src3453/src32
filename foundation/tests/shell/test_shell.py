"""Foundation shell on src32_testbench (doc/spec_Foundation_shell.md).

Builds the boot image with foundation/boot/build.py, loads foundation.wax
with a fresh copy of foundation.img in IDC slot 0 (the boot drive, where fs
finds /bin), types keys through the testbench's PeC input (--type) and
compares the PCG text screen (--dump-pcg). The kernel stops the machine at
STOP_TICKS with R1 = 42.

    python -m unittest discover -s foundation/tests/shell -v

CLANG and SRC32_TESTBENCH override executable discovery.
Functional checks use cached; restart scheduling and one CPU-accounting
snapshot use pipeline. FOUNDATION_TEST_CPU overrides the engine for all checks.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / 'tools/fs2'))
import fs2  # noqa: E402
STOP_TICKS = 1000  # 10 seconds at 100 Hz, including long command batches
# FND_MM=nommu forces physical memory; otherwise CPUID decides the actual backend.
FRAMES = 660
# Keys typed before the shell is up (about frame 120: fs checks the boot
# volume, then init reads /bin/shell.wax) wait in the console's type-ahead.
FIRST_FRAME = 30
STEP_FRAMES = 6    # between two --type batches
BANNER = ['Foundation OS (kernel ABI 1.0)', 'Foundation shell 1.0']  # §2.1


def find_testbench():
    suffix = '.exe' if os.name == 'nt' else ''
    if os.environ.get('SRC32_TESTBENCH'):
        return Path(os.environ['SRC32_TESTBENCH'])
    for profile in ('release', 'debug'):
        candidate = ROOT / 'target' / profile / ('src32_testbench' + suffix)
        if candidate.is_file():
            return candidate
    raise RuntimeError('Build cargo build --bin src32_testbench or set SRC32_TESTBENCH')


class ShellTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.harness = find_testbench()
        cls.temp = tempfile.TemporaryDirectory(prefix='foundation-shell-')
        cls.work = Path(cls.temp.name)
        command = [sys.executable, str(ROOT / 'foundation/boot/build.py'), str(cls.work),
                   '--stop-ticks', str(STOP_TICKS)]
        clang = os.environ.get('CLANG') or shutil.which('clang')
        if clang:
            command += ['--clang', clang]
        result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8',
                                errors='replace', timeout=600)
        if result.returncode != 0:
            raise RuntimeError(result.stdout + result.stderr)
        cls.image = cls.work / 'foundation.wax'
        cls.disk = (cls.work / 'foundation.img').read_bytes()

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def free_kib(self, rows):
        """Free memory depends on the image sizes and the backend: require a
        positive value and normalize it to N."""
        out = []
        for row in rows:
            match = re.match(r'^( +)(\d+)( KiB free)$', row)
            if match:
                self.assertGreater(int(match.group(2)), 0, row)
                row = ' ' * (len(match.group(1)) + len(match.group(2)) - 1) + 'N' + match.group(3)
            match = re.match(r'^(Mem: \d+K total, )(\d+)(K free)$', row)
            if match:
                self.assertGreater(int(match.group(2)), 0, row)
                row = match.group(1) + 'N' + match.group(3)
            out.append(row)
        return out

    def free_line(self, kib):
        return '%8s KiB free' % 'N'

    def mem_line(self, kib):
        return 'Mem: 16384K total, NK free'

    def screen(self, *batches, step=STEP_FRAMES, at_frames=None, config=None, cpu='cached', final=(), keys=(), audio=False):
        """Types each batch STEP frames after the previous one; returns the
        screen rows without the trailing blank rows. config is the text of a
        config.yaml for this run only."""
        run = Path(tempfile.mkdtemp(dir=self.work))
        (run / 'disk.img').write_bytes(self.disk)
        (run / 'config.yaml').write_text(
            (config or 'memory:\n  ram_mib: 16\n  vram_mib: 8\n') +
            'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n',
            encoding='utf-8')
        cpu = os.environ.get('FOUNDATION_TEST_CPU', cpu)
        command = [str(self.harness), str(self.image), '42', '--cpu', cpu,
                   '--frames', str(FRAMES), '--dump-pcg']
        if audio:
            command += ['--dump-audio', str(run / 'audio.pcm')]
        for i, text in enumerate(batches):
            frame = at_frames[i] if at_frames is not None else FIRST_FRAME + step * i
            command += ['--type', f'{frame}={text}']
        for address, value in final:
            command += ['--expect-final-mem-u8', f'{address:#x}={value}']
        for key in keys:
            command += ['--key', key]
        self.last_run = run
        result = subprocess.run(command, cwd=run, capture_output=True, text=True,
                                encoding='utf-8', errors='replace', timeout=600)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        lines = result.stdout.splitlines()
        rows = lines[lines.index('PCG SCREEN BEGIN') + 1:lines.index('PCG SCREEN END')]
        while rows and not rows[-1]:
            rows.pop()
        return self.free_kib(rows)

    def test_banner_and_external_commands(self):
        # echo, uname and free are /bin programs (§10.3); names are
        # case-insensitive (§1, §7.1).
        self.assertEqual(self.screen('echo hello   world\\n', 'UName\\n', 'echo\\n', 'free\\n'), BANNER + [
            '/> echo hello   world',
            'hello world',
            '/> UName',
            BANNER[0],
            '/> echo',
            '',
            '/> free',
            '   16384 KiB total',
            self.free_line(4096),
            '    8192 KiB VRAM',
            '    1024 KiB PCMRAM',
            '/>',
        ])

    def test_exec_after_image_replacement(self):
        # disk's read cache must discard old executable sectors on overwrite.
        self.assertEqual(self.screen(
            'echo before\\n', 'cp -f /bin/uname.wax /bin/echo.wax\\n', 'echo\\n'), BANNER + [
            '/> echo before',
            'before',
            '/> cp -f /bin/uname.wax /bin/echo.wax',
            '/> echo',
            BANNER[0],
            '/>',
        ])

    def test_free_reports_installed_memory(self):
        # The kernel takes the sizes from the BMC (spec_BMC_DMAC.md §1.5);
        # the free memory is whatever pages the processes have left.
        self.assertEqual(self.screen('free\\n', config='memory:\n  ram_mib: 20\n  vram_mib: 8\n'),
                         BANNER + [
            '/> free',
            '   20480 KiB total',
            self.free_line(0),
            '    8192 KiB VRAM',
            '    1024 KiB PCMRAM',
            '/>',
        ])

    def test_sysinfo(self):
        # §10.3 sysinfo: Fastfetch-like summary from sys_info, the root
        # volume and the console. Free memory and uptime vary with the run;
        # the disk sizes come from the built image.
        vol = fs2.Volume(bytearray(self.disk))
        total = fs2.PAYLOAD * (vol.sb['total_blocks'] - vol.sb['data_start'])
        free = fs2.PAYLOAD * len(vol.free_blocks())

        def scaled(size):
            units = ('B', 'KiB', 'MiB', 'GiB')
            unit, divisor = 0, 1
            while unit + 1 < len(units) and divisor <= size // 1024:
                divisor, unit = divisor * 1024, unit + 1
            whole, rest = divmod(size, divisor)
            if unit == 0:
                return f'{whole} B'
            tenths = (rest * 10 + divisor // 2) // divisor
            if tenths == 10:
                whole, tenths = whole + 1, 0
                if whole == 1024 and unit + 1 < len(units):
                    whole, unit = 1, unit + 1
            return f'{whole}.{tenths} {units[unit]}' if tenths else f'{whole} {units[unit]}'

        rows = self.screen('sysinfo\\n')
        # The used amount and the uptime depend on the image and timing.
        rows = [re.sub(r'^((?:   [#]+ *)?Uptime: ).*$', r'\1N', row) for row in rows]
        rows = [re.sub(r'(Memory: )\S+ \S+( / )', r'\1N\2', row) for row in rows]
        self.assertEqual(rows, BANNER + [
            '/> sysinfo',
            '   ##########  OS: Foundation OS (kernel ABI 1.0)',
            '   ##########  Host: CPT32 (SRC32)',
            '   ##          Uptime: N',
            '   ##          Processes: 11',
            '   ########    Memory: N / 16 MiB',
            '   ########    VRAM: 8 MiB',
            '   ##          PCMRAM: 1 MiB',
            f'   ##          Disk (/): FS2, {scaled(free)} free of {scaled(total)} (0, rw)',
            '   ##          Display: 80x30, 8x8',
            '   ##          Keyboard: en_US',
            '/>',
        ])
        # 40 columns: no logo beside the rows, and the summary still fits.
        # mode clears the display first, so its command line is gone.
        rows = self.screen('mode 40\\n', 'sysinfo\\n')
        self.assertEqual(rows[:2], ['/> sysinfo', 'OS: Foundation OS (kernel ABI 1.0)'])
        self.assertFalse(any('##########' in row for row in rows), rows)
        self.assertEqual(rows[-1], '/>')
        # No arguments.
        self.assertEqual(self.screen('sysinfo x\\n'), BANNER + [
            '/> sysinfo x', 'usage: sysinfo', '/>'])

    def test_ticks_keep_100_hz_at_another_system_clock(self):
        # The kernel derives the tick period from the BMC's SYSTEM_CLOCK
        # (spec_BMC_DMAC.md §1.6): 8 s of frames are 8 s of uptime. A period
        # fixed for 48 MHz would reach STOP_TICKS before the command is typed.
        rows = self.screen('sysinfo\\n', at_frames=[480], config=(
            'cpu:\n  clock_mhz: 100\nmemory:\n  ram_mib: 16\n  vram_mib: 8\n'))
        uptime = [row.split('Uptime: ')[1] for row in rows if 'Uptime: ' in row]
        self.assertEqual(len(uptime), 1, rows)
        self.assertIn(uptime[0], ('7s', '8s'))

    def test_diskinfo(self):
        # §10.3 diskinfo: the format, slot, flags and data-area capacity of
        # the volume that contains each path (FS_VOLUME_INFO).
        vol = fs2.Volume(bytearray(self.disk))
        root_total = fs2.PAYLOAD * (vol.sb['total_blocks'] - vol.sb['data_start'])
        root_free = fs2.PAYLOAD * len(vol.free_blocks())
        tmp = fs2.layout(96, 0, 32)  # fs/main.c: TMP_SECTORS, TMP_INODES
        tmp_total = fs2.PAYLOAD * (96 - tmp['data_start'])
        root = ['/:', '  format: FS2', '  slot: 0', '  flags: rw',
                f'  total: {root_total} bytes', f'  used: {root_total - root_free} bytes',
                f'  free: {root_free} bytes']
        ram = ['/tmp:', '  format: RAM', '  slot: -', '  flags: rw',
               f'  total: {tmp_total} bytes', '  used: 0 bytes', f'  free: {tmp_total} bytes']

        def scaled(size):
            units = ('B', 'KiB', 'MiB', 'GiB', 'TiB', 'PiB', 'EiB')
            unit, divisor = 0, 1
            while unit + 1 < len(units) and divisor <= size // 1024:
                divisor, unit = divisor * 1024, unit + 1
            whole, rest = divmod(size, divisor)
            if unit == 0:
                return f'{whole} B'
            tenths = (rest * 10 + divisor // 2) // divisor
            if tenths == 10:
                whole, tenths = whole + 1, 0
                if whole == 1024 and unit + 1 < len(units):
                    whole, unit = 1, unit + 1
            return f'{whole}.{tenths} {units[unit]}' if tenths else f'{whole} {units[unit]}'

        root_scaled = [*root[:4], f'  total: {scaled(root_total)}',
                       f'  used: {scaled(root_total - root_free)}', f'  free: {scaled(root_free)}']
        ram_scaled = [*ram[:4], f'  total: {scaled(tmp_total)}', '  used: 0 B',
                      f'  free: {scaled(tmp_total)}']
        self.assertEqual(scaled(43180), '42.2 KiB')
        # A whole 30-row screen per group: these outputs do not fit together.
        self.assertEqual(self.screen('diskinfo /\\n', 'diskinfo\\n'), BANNER + [
            '/> diskinfo /', *root_scaled, '/> diskinfo', '.:', *root_scaled[1:], '/>'])
        self.assertEqual(self.screen('diskinfo /tmp\\n', 'diskinfo /dev\\n'), BANNER + [
            '/> diskinfo /tmp', *ram_scaled, '/> diskinfo /dev', '/dev:', '  format: virtual',
            '  slot: -', '  flags: ro', '  capacity: none', '/>'])
        self.assertEqual(self.screen('diskinfo -u /\\n', 'diskinfo -u /tmp\\n'), BANNER + [
            '/> diskinfo -u /', *root, '/> diskinfo -u /tmp', *ram, '/>'])
        self.assertEqual(self.screen('diskinfo nope\\n', 'diskinfo /tmp nope; echo $?\\n',
                                     'diskinfo -x /\\n'), BANNER + [
            '/> diskinfo nope', 'diskinfo: nope: not found (-10)',
            '/> diskinfo /tmp nope; echo $?', *ram_scaled,
            '', 'diskinfo: nope: not found (-10)', '-10',
            '/> diskinfo -x /', 'usage: diskinfo [-u] [path...]', '/>'])

    def test_quotes_and_variables(self):
        # §3.2, §5.1: values are not split again; '...' expands nothing.
        self.assertEqual(self.screen(
            'SET "MSG=hello  world"\\n',
            'echo $msg ${MSG}x \'$MSG\' "[$MSG]" \\\\$MSG a"b c"d $ $?\\n',
            'set msg\\n', 'set\\n', 'set MSG=\\n', 'set msg\\n', 'echo [$NOPE] $0 $# [$1]\\n'), BANNER + [
            '/> SET "MSG=hello  world"',
            '/> echo $msg ${MSG}x \'$MSG\' "[$MSG]" \\$MSG a"b c"d $ $?',
            'hello  world hello  worldx $MSG [hello  world] $MSG ab cd $ 0',
            '/> set msg',
            'hello  world',
            '/> set',
            'MSG=hello  world',
            'PATH=/bin',
            '/> set MSG=',
            '/> set msg',
            'set: msg: not found (-10)',
            '/> echo [$NOPE] $0 $# [$1]',
            '[] shell 0 []',
            '/>',
        ])

    def test_conditionals_and_status(self):
        # §4: && and || from the left; a command that does not run keeps $?.
        self.assertEqual(self.screen(
            'foo && echo a || echo b\\n', 'nope; echo $?\\n', 'echo x || nope; echo $?\\n',
            'exit x; echo $?\\n'), BANNER + [
            '/> foo && echo a || echo b',
            'foo: command not found (-10)',
            'b',
            '/> nope; echo $?',
            'nope: command not found (-10)',
            '-10',
            '/> echo x || nope; echo $?',
            'x',
            '0',
            '/> exit x; echo $?',
            'usage: exit [code]',
            '-2',
            '/>',
        ])

    def test_syntax_errors_run_nothing(self):
        self.assertEqual(self.screen(
            'echo "abc\\n', 'echo a; ; echo b\\n', 'echo a | b\\n', 'echo a &\\n', 'echo a &&\\n',
            '> x\\n', 'echo a\\\\\\n', '  # comment\\n', 'echo a#b 2>&1; echo $?\\n'), BANNER + [
            '/> echo "abc',
            'shell: unterminated quote: invalid argument (-2)',
            '/> echo a; ; echo b',
            'shell: syntax error: invalid argument (-2)',
            '/> echo a | b',
            'b: command not found (-10)',
            '/> echo a &',
            "shell: '&': not supported (-13)",
            '/> echo a &&',
            'shell: syntax error: invalid argument (-2)',
            '/> > x',
            'shell: syntax error: invalid argument (-2)',
            '/> echo a\\',
            'shell: trailing \\: invalid argument (-2)',
            '/>   # comment',
            '/> echo a#b 2>&1; echo $?',
            'a#b',
            '0',
            '/>',
        ])

    def test_help_lists_only_builtins(self):
        # §10: cd, set, help and exit are built in; help names the shell.
        self.assertEqual(self.screen('help\\n', 'help cd\\n', 'help ls\\n'), BANNER + [
            '/> help',
            BANNER[1],
            'cd      change the current directory',
            'set     show or set variables',
            'help    show help',
            'exit    leave the shell',
            'Other commands are programs found in $PATH.',
            '/> help cd',
            'usage: cd [path]',
            '/> help ls',
            'help: ls: not found (-10)',
            '/>',
        ])

    def test_keymap(self):
        # The testbench types US keys; ja_JP reinterprets the same usages as
        # JIS keys ([ -> @, = -> ^, Shift+- -> =). Keys are decoded when typed,
        # so each batch waits for the previous command. Typing "_" (Shift+-)
        # cannot restore en_US here: on JIS it is Shift+Ro, which the
        # testbench cannot type.
        rows = self.screen('keymap\\n', 'echo [=-\\n', 'keymap fr_FR\\n', 'keymap ja_JP\\n', 'keymap\\n',
                           'echo [=-\\n', step=40)
        self.assertEqual(rows[2:], [
            '/> keymap', 'en_US', '/> echo [=-', '[=-',
            '/> keymap fr_FR', 'usage: keymap [en_US|ja_JP]',
            '/> keymap ja_JP', '/> keymap', 'ja_JP', '/> echo @^-', '@^-', '/>'])

    def test_ls(self):
        # §10.3, §10.4: names sorted ignoring case, -l with the totals, a
        # file path lists just that file, errors use the §11.1 format.
        rows = self.screen('echo a > B.txt\\n', 'echo a > a.txt\\n', 'ls /tmp\\n', 'ls\\n', 'ls /bin/echo.wax\\n',
                           'ls /nope\\n', 'ls -x\\n')
        self.assertEqual(rows[:2], BANNER)
        self.assertIn('/> ls', rows)
        self.assertTrue(any(row.startswith('a.txt  B.txt  ') for row in rows), rows)
        self.assertIn('/bin/echo.wax', rows)
        self.assertIn('ls: /nope: not found (-10)', rows)
        self.assertIn('usage: ls [-1l] [path...]', rows)

    def test_ls_output_boundaries(self):
        # Check redirected LF bytes and console spacing between path listings.
        rows = self.screen('mkdir /names\\n', 'mkdir /empty\\n',
                           'echo a > /names/B.txt\\n', 'echo a > /names/a.txt\\n',
                           'ls /names > /list.txt\\n', 'ls /empty > /empty.txt\\n',
                           'ls /names /empty /names/a.txt\\n')
        self.assertEqual(rows[-9:], [
            '/> ls /names /empty /names/a.txt',
            '/names:', 'a.txt  B.txt', '', '/empty:', '',
            '/names/a.txt:', '/names/a.txt', '/>',
        ])
        vol = fs2.Volume(bytearray((self.last_run / 'disk.img').read_bytes()), allow_dirty=True)
        self.assertEqual(vol.read(vol.resolve('/list.txt')), b'a.txt\nB.txt\n')
        self.assertEqual(vol.read(vol.resolve('/empty.txt')), b'')

    def test_tree(self):
        # §10.3: ASCII branches, siblings sorted like ls (case folded),
        # nested prefixes, -d lists directories only, totals cover every path,
        # errors use the §11.1 format and do not stop the other paths.
        rows = self.screen('mkdir /t\\n', 'mkdir /t/Sub\\n', 'mkdir /t/empty\\n',
                           'echo a > /t/b.txt\\n', 'echo a > /t/Sub/x.txt\\n',
                           'tree /t\\n', 'tree -d /t\\n')
        text = '\n'.join(rows)
        self.assertIn('/> tree /t\n/t\n|-- b.txt\n|-- empty\n`-- Sub\n    `-- x.txt\n\n2 directories, 2 files', text)
        self.assertIn('/> tree -d /t\n/t\n|-- empty\n`-- Sub\n\n2 directories', text)
        rows = self.screen('echo a > /f.txt\\n', 'tree /nope /f.txt\\n', 'tree -x\\n')
        self.assertIn('tree: /nope: not found (-10)', rows)
        self.assertIn('/f.txt', rows)
        self.assertIn('0 directories, 1 file', rows)
        self.assertIn('usage: tree [-d] [path...]', rows)

    def test_ls_column_width(self):
        long_name = 'b' * 68
        rows = self.screen('mkdir /names\\n', 'echo a > /names/a.txt\\n',
                           f'echo a > /names/{long_name}\\n', 'echo a > /names/c.txt\\n',
                           'ls /names\\n', 'ls -1 /names\\n')
        self.assertEqual(rows[-8:], [
            '/> ls /names', 'a.txt'.ljust(70) + 'c.txt', long_name,
            '/> ls -1 /names', 'a.txt', long_name, 'c.txt', '/>',
        ])

    def test_ls_long(self):
        rows = self.screen('ls -l /bin\\n')
        self.assertTrue(any(r.endswith('  ls.wax') and '  <DIR>' not in r for r in rows), rows)
        self.assertTrue(any(r.endswith(' file(s), 1 dir(s)') or ' file(s), 0 dir(s)' in r for r in rows), rows)

    def test_cat_and_cp(self):
        # §10.3, §10.5: cat joins its files, cp refuses an existing target
        # unless -f, copies into a directory and rejects the same file.
        rows = self.screen(
            'echo hello > a.txt\\n', 'cat a.txt\\n', 'cp a.txt b.txt\\n', 'cat b.txt a.txt\\n', 'cp a.txt b.txt\\n',
            'echo new > a.txt\\n', 'cp -f a.txt b.txt\\n', 'cat b.txt\\n', 'cp a.txt a.txt\\n', 'cat /bin\\n', 'cat\\n',
            'cp -x a b\\n')
        self.assertEqual(rows, BANNER + [
            '/> echo hello > a.txt',
            '/> cat a.txt',
            'hello',
            '/> cp a.txt b.txt',
            '/> cat b.txt a.txt',
            'hello',
            'hello',
            '/> cp a.txt b.txt',
            'cp: b.txt: already exists (-11)',
            '/> echo new > a.txt',
            '/> cp -f a.txt b.txt',
            '/> cat b.txt',
            'new',
            '/> cp a.txt a.txt',
            'cp: a.txt: invalid argument (-2)',
            '/> cat /bin',
            'cat: /bin: is a directory (-65)',
            '/> cat',
            'usage: cat path...',
            '/> cp -x a b',
            'usage: cp [-f] src... dst',
            '/>',
        ])

    def test_directory_commands(self):
        # §10.3, §10.5: mkdir, mv, rm and rmdir; a failed target does not stop
        # the rest. The screen scrolls, so only the tail is compared.
        rows = self.screen(
            'echo x > a.txt\\n', 'mkdir d\\n', 'cp a.txt a.txt d\\n', 'mv a.txt d/c.txt\\n',
            'mv d/c.txt d/a.txt\\n', 'rmdir d\\n', 'rm d/c.txt nope d/a.txt\\n', 'rmdir d\\n')
        self.assertEqual(rows[-9:], [
            '/> mv a.txt d/c.txt',
            '/> mv d/c.txt d/a.txt',
            'mv: d/c.txt: already exists (-11)',
            '/> rmdir d',
            'rmdir: d: directory not empty (-66)',
            '/> rm d/c.txt nope d/a.txt',
            'rm: nope: not found (-10)',
            '/> rmdir d',
            '/>',
        ])

    def test_paths_and_file_system(self):
        # §7.1 against the fs service on the boot disk: writes work, globs
        # are not there yet.
        self.assertEqual(self.screen(
            'echo a > out.txt\\n', 'echo *.txt\\n', 'ls out.txt\\n', 'cd /bin\\n', 'pwd\\n',
            './echo.wax a\\n', './echo b\\n', 'cd ..\\n', 'bin/x.wax\\n', 'cd nope\\n'), BANNER + [
            '/> echo a > out.txt',
            '/> echo *.txt',
            'shell: *.txt: not supported (-13)',
            '/> ls out.txt',
            'out.txt',
            '/> cd /bin',
            '/bin> pwd',
            '/bin',
            '/bin> ./echo.wax a',
            'a',
            '/bin> ./echo b',
            './echo: bad format (-12)',
            '/bin> cd ..',
            '/> bin/x.wax',
            'bin/x.wax: not found (-10)',
            '/> cd nope',
            'cd: nope: not found (-10)',
            '/>',
        ])

    def test_redirects_reach_the_disk(self):
        # /tmp is RAM, /dev/null takes anything, and a file written to "/"
        # lands on the FS2 volume in dd0 (the same volume as /dd/0).
        rows = self.screen('echo hi > /tmp/a.txt\\n', 'cd /tmp\\n', 'pwd\\n', 'echo y > /dev/null\\n',
                           'echo hello disk > /note.txt\\n', 'cd /dd/0\\n', 'pwd\\n', 'cd /dd/1\\n')
        self.assertEqual(rows, BANNER + [
            '/> echo hi > /tmp/a.txt',
            '/> cd /tmp',
            '/tmp> pwd',
            '/tmp',
            '/tmp> echo y > /dev/null',
            '/tmp> echo hello disk > /note.txt',
            '/tmp> cd /dd/0',
            '/dd/0> pwd',
            '/dd/0',
            '/dd/0> cd /dd/1',
            'cd: /dd/1: not found (-10)',
            '/dd/0>',
        ])
        # The machine stops without unmounting, so the volume stays DIRTY
        # (FS2 §9.1); its files are still readable.
        volume = fs2.Volume(bytearray((self.last_run / 'disk.img').read_bytes()), allow_dirty=True)
        self.assertEqual(volume.read(volume.resolve('/note.txt')), b'hello disk\n')

    def test_line_editing_and_history(self):
        # §9.2: arrows, Home, End, Backspace, Delete, history and Ctrl+C.
        # Lines typed ahead are edited in order, but the console takes Ctrl+C
        # as soon as the key arrives (§8.4): it must come after the earlier
        # commands have finished and "echo nope" is on the line, or it would
        # kill a running command instead, depending on guest speed.
        self.assertEqual(self.screen(
            'echo wrld\\L\\L\\Lo\\n', 'xecho hi\\H\\X\\E!\\n', 'echo abcd\\b\\bef\\n', '\\n',
            '\\U\\U\\n', '\\U\\U\\U\\D\\n', 'echo nope\\L\\L', '\\C', 'echo $?\\n',
            at_frames=[30, 36, 42, 48, 54, 60, 66, 430, 436]), BANNER + [
            '/> echo world',
            'world',
            '/> echo hi!',
            'hi!',
            '/> echo abef',
            'abef',
            '/>',
            '/> echo hi!',
            'hi!',
            '/> echo abef',
            'abef',
            '/> echo nope^C',
            '/> echo $?',
            '0',
            '/>',
        ])

    def test_clear_and_scrolling(self):
        batches = ['echo first\\n', 'clear\\n'] + [f'echo line{i}\\n' for i in range(20)]
        rows = self.screen(*batches, step=4)
        # 20 commands of 2 rows and the prompt scroll the cleared screen by 11.
        self.assertEqual(len(rows), 30)
        self.assertEqual(rows[0], 'line5')
        self.assertEqual(rows[-3:], ['/> echo line19', 'line19', '/>'])
        self.assertNotIn('first', '\n'.join(rows))

    def test_exit_restarts_shell(self):
        # EXIT ends the shell; init starts it again. ps shows the services,
        # init, the new shell and ps itself; exited processes are gone.
        rows = self.screen('exit 3\\n', 'ps\\n', step=20, cpu='pipeline')
        self.assertEqual(rows[:7], BANNER + ['/> exit 3'] + BANNER + ['/> ps', '  PID PARENT STATE PRIO     MEM NAME'])
        # MEM depends on the build. After spawn, fnd__exec frees its images
        # before the shell calls wait. A time-slice expiry in that cleanup
        # lets ps snapshot the ready shell (RUN) before it blocks in wait.
        # The pipe, pty, netfs, GUI and SLINK file services are pids 4 to 8 and
        # shift the later pids.
        pipe = [r'    4      0 BLOCK    1 +[1-9][0-9]*K pipe', r'    5      0 BLOCK    1 +[1-9][0-9]*K pty',
                r'    6      0 BLOCK    1 +[1-9][0-9]*K netfs',
                r'    7      0 BLOCK    1 +[1-9][0-9]*K guisrv',
                r'    8      0 BLOCK    2 +[1-9][0-9]*K slinkfsd']
        shift = len(pipe)
        patterns = [r'    1      0 BLOCK    1 +[1-9][0-9]*K console',
                    r'    2      0 BLOCK    1 +[1-9][0-9]*K disk',
                    r'    3      0 BLOCK    1 +[1-9][0-9]*K fs',
                    *pipe,
                    r'%5d %6d BLOCK    1 +[1-9][0-9]*K init' % (4 + shift, 0),
                    r'%5d %6d (RUN  |BLOCK)    2 +[1-9][0-9]*K shell' % (6 + shift, 4 + shift),
                    r'%5d %6d RUN      2 +[1-9][0-9]*K ps' % (7 + shift, 6 + shift)]
        self.assertEqual(len(rows), 14 + shift, rows)
        for row, pattern in zip(rows[7:], patterns):
            self.assertRegex(row, '^' + pattern + '$')
        self.assertEqual(rows[-1], '/>')

    def test_top_snapshot_and_return_to_shell(self):
        rows = self.screen('top -n 1\\n', 'echo done\\n', at_frames=[30, 300], cpu='pipeline')
        self.assertEqual(rows[:4], BANNER + ['/> top -n 1', 'top - CPU (q/Ctrl+C to quit)'])
        self.assertRegex(rows[4], r'^user +\d+\.\d%  kernel~ +\d+\.\d%  idle +\d+\.\d%$')
        self.assertEqual(rows[5:7], [self.mem_line(4096),
                                    '  CPU%   PID PARENT STATE PRIO     MEM NAME'])
        # /bin/top runs beside the services, init and the shell, busiest first.
        shift = 5  # the pipe, pty, netfs, guisrv and slinkfsd services
        names = sorted(row.split()[-1] for row in rows[7:13 + shift])
        self.assertEqual(names, sorted(['console', 'disk', 'fs', 'init', 'pipe', 'pty', 'netfs', 'guisrv', 'slinkfsd', 'shell', 'top']))
        for row in rows[7:13 + shift]:
            self.assertRegex(row, r'^ +\d+\.\d% +\d+ +\d+ (RUN  |BLOCK) +[12] +[1-9][0-9]*K \w+$')
        self.assertEqual(rows[13 + shift:], ['/> echo done', 'done', '/>'])
        # Check measured proportions, rather than pinning costs to one build.
        values = [float(v.rstrip('%')) for v in rows[4].split() if v.endswith('%')]
        self.assertTrue(all(0 <= v <= 100 for v in values))
        self.assertAlmostEqual(sum(values), 100, delta=0.3)
        self.assertGreater(values[1], 0)
        self.assertGreater(values[2], 50)

    def test_top_multiple_snapshots(self):
        rows = self.screen('top -n 2\\n')
        # Two snapshots are taller than the 30-row screen, so the command line
        # and the first header scroll off. What stays is the end of the first
        # snapshot's process table followed by the whole second snapshot.
        process = r'^ +\d+\.\d% +\d+ +\d+ (RUN  |BLOCK) +[12] +[1-9][0-9]*K \w+$'
        self.assertEqual(rows.count('top - CPU (q/Ctrl+C to quit)'), 1, rows)
        header = rows.index('top - CPU (q/Ctrl+C to quit)')
        self.assertGreater(header, 0, rows)
        self.assertRegex(rows[header - 1], process)
        self.assertRegex(rows[-2], process)
        self.assertEqual(rows[-1], '/>')

    def test_top_refresh_and_quit(self):
        for quit_key in ('q', '\\C'):
            with self.subTest(quit_key=quit_key):
                rows = self.screen('top\\n', quit_key, 'echo done\\n', at_frames=[30, 290, 320])
                self.assertEqual(rows[0], 'top - CPU (q/Ctrl+C to quit)')
                self.assertIn(self.mem_line(4096), rows)
                self.assertEqual(rows[-3:], ['/> echo done', 'done', '/>'])

    def test_ctrl_c_kills_running_command(self):
        # §9.3: the break thread kills the running program; $? is KILLED (-20)
        # and ^C goes to STDERR. top ignores nothing here: the shell never
        # passes Ctrl+C to the child.
        rows = self.screen('top\\n', '\\C', 'echo $?\\n', at_frames=[30, 290, 320])
        self.assertTrue(any('^C' in row for row in rows), rows)  # the row depends on where top was drawing
        self.assertEqual(rows[-3:], ['/> echo $?', '-20', '/>'])

    def test_ctrl_c_interrupts_a_blocked_read(self):
        # less waits in CON_READ_KEY for a cursor/edit key; Ctrl+C fails the read with
        # INTERRUPTED (§8.4) and the shell kills less. Repeating works.
        rows = self.screen('less /bin/echo.wax\\n', '\\C', 'less /bin/echo.wax\\n', '\\C', 'echo $?\\n', 'echo again\\n',
                           at_frames=[30, 300, 330, 360, 390, 420],
                           final=[(0x8000F007, 1)])
        self.assertTrue(any('^C' in row for row in rows), rows)
        # Shell interruption clears old TUI rows, including their tails.
        self.assertEqual(rows[-5:], ['/> echo $?', '-20', '/> echo again', 'again', '/>'])

    def test_top_invalid_arguments_and_help(self):
        # top is /bin/top.wax, not a built-in (§10.3), so help does not know it.
        rows = self.screen('top -n 0\\n', 'top -n -1\\n', 'top -n x\\n',
                           'top -n\\n', 'top extra\\n', 'help top\\n')
        self.assertEqual(rows.count('usage: top [-n count]'), 5)
        self.assertEqual(rows[-2:], ['help: top: not found (-10)', '/>'])


    def test_programs_import_libfnd(self):
        # The shell and the commands are WAX v4 that import the WAL fnd from
        # /lib (build.py, Foundation §9.5); every file under root is v4.
        root = self.work / 'root'
        fnd = (root / 'lib/fnd.1.wal').read_bytes()
        self.assertEqual(fnd[4:8], b'\x00\x04\x00\x02')  # v4 WAL
        self.assertIn(b'needs fsck', fnd)
        for path in [*root.glob('bin/*.wax'), *root.glob('lib/*.wal')]:
            self.assertEqual(path.read_bytes()[4:6], b'\x00\x04', path.name)
        for name in ('shell', 'echo', 'ps'):
            image = (root / 'bin' / f'{name}.wax').read_bytes()
            self.assertEqual(image[4:8], b'\x00\x04\x00\x01', name)  # v4 WAX
            self.assertIn(b'fnd_write\x00', image)  # an import
            self.assertNotIn(b'needs fsck', image)  # strerror lives in fnd

    def test_hexdump_and_waxinfo_payloads(self):
        # hexdump (canonical dump, -s/-n, several files, errors) and waxinfo
        # -x/-D, which show the payloads with the same writers.
        sys.path.insert(0, str(ROOT / 'tools/wax'))
        import wax
        import wax4
        v2 = wax.pack(0x100, 0, [(0x100, bytes(8))])
        v4 = wax4.build('wal', image_id='demo.four', text=wax4.Segment(bytes(8)),
                        data=wax4.Segment(b'ABC\x00' + bytes(12), memory_size=16)).data
        original = self.disk
        try:
            vol = fs2.Volume(bytearray(self.disk))
            for name, data in (('d.bin', bytes(range(40)) + b'Hi'), ('v2.wax', v2), ('v4.wal', v4)):
                vol.put('/' + name, bytes(data), mode=0x24)
            self.disk = bytes(vol.img)
            rows = self.screen('hexdump d.bin > h1.txt\\n', 'hexdump -s 0x10 -n 5 d.bin > h2.txt\\n',
                               'hexdump d.bin v2.wax > h3.txt\\n', 'waxinfo -x /v4.wal > x4.txt\\n',
                               'waxinfo -Dx /v2.wax > x2.txt\\n', 'waxinfo -D /v4.wal > d4.txt\\n',
                               'hexdump nope\\n', 'hexdump\\n', step=20)
        finally:
            self.disk = original
        self.assertEqual(rows[-5:], ['/> hexdump nope', 'hexdump: nope: not found (-10)',
                                     '/> hexdump', 'usage: hexdump [-s OFFSET] [-n LENGTH] FILE...', '/>'])
        vol = fs2.Volume(bytearray((self.last_run / 'disk.img').read_bytes()), allow_dirty=True)

        def text(path):
            return vol.read(vol.resolve(path)).decode('utf-8')

        self.assertEqual(text('/h1.txt'), '\n'.join([
            '00000000  00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F  |................|',
            '00000010  10 11 12 13 14 15 16 17  18 19 1A 1B 1C 1D 1E 1F  |................|',
            '00000020  20 21 22 23 24 25 26 27  48 69                    | !"#$%&\'Hi|',
            '0000002A', '']))
        self.assertEqual(text('/h2.txt'), '\n'.join([
            '00000010  10 11 12 13 14                                    |.....|',
            '00000015', '']))
        self.assertIn('d.bin:\n00000000  00 01', text('/h3.txt'))
        self.assertIn('\nv2.wax:\n00000000  57 41 58 00', text('/h3.txt'))
        x4 = text('/x4.txt')
        self.assertIn('\nTEXT #0 at 0x00000000 (8 bytes):\n00000000  00 00 00 00 00 00 00 00 ', x4)
        self.assertIn('\nDATA #1 at 0x00000000 (16 bytes):\n00000000  41 42 43 00 ', x4)
        x2 = text('/x2.txt')
        self.assertIn('\nBlock #0 at 0x00000100 (8 bytes):\n', x2)
        self.assertIn('Hex dump:\n00000100  00 00 00 00 00 00 00 00 ', x2)
        self.assertIn('Disassembly:\n', x2)
        d4 = text('/d4.txt')
        self.assertIn('\nTEXT #0 at 0x00000000 (8 bytes):\n', d4)
        self.assertNotIn('DATA #1', d4)  # -D shows code only
        self.assertNotIn('Segments', d4)  # no structure unless asked

    def test_pipes(self):
        # §6a: stages run at once; STDOUT of one is STDIN of the next, $? is the last stage's.
        original = self.disk
        try:
            vol = fs2.Volume(bytearray(self.disk))
            vol.put('/in.txt', b'one\ntwo\nthree\n', mode=0x24)
            self.disk = bytes(vol.img)
            rows = self.screen('echo hi | cat\\n', 'cat in.txt | cat | cat > out.txt\\n', 'cat out.txt\\n',
                               'echo x | cd /\\n', 'echo a |\\n', 'echo a | | cat\\n',
                               'cat nope | cat; echo $?\\n', step=15)
        finally:
            self.disk = original
        self.assertEqual(rows[len(BANNER):], [
            '/> echo hi | cat', 'hi',
            '/> cat in.txt | cat | cat > out.txt',
            '/> cat out.txt', 'one', 'two', 'three',
            '/> echo x | cd /', 'cd: built-in command in a pipeline: not supported (-13)',
            '/> echo a |', 'shell: syntax error: invalid argument (-2)',
            '/> echo a | | cat', 'shell: syntax error: invalid argument (-2)',
            '/> cat nope | cat; echo $?', 'cat: nope: not found (-10)', '0',
            '/>'])

    def test_tab_completion(self):
        # §9.2: Tab completes a command name at the start of a command and a path
        # elsewhere; a unique match gets "/" (directory) or a space, an ambiguous
        # one is extended to the common prefix and then listed.
        original = self.disk
        try:
            vol = fs2.Volume(bytearray(self.disk))
            vol.put('/alpha.txt', b'A\n', mode=0x24)
            vol.put('/alpine.txt', b'B\n', mode=0x24)
            vol.put('/zeta.txt', b'Z\n', mode=0x24)
            self.disk = bytes(vol.img)
            rows = self.screen('ech\\thi\\n', 'cat ze\\t\\n', 'cat al\\t', '\\C', 'cat alp\\t', '\\C', 'cat /bi\\t', '\\C',
                               at_frames=[30, 60, 90, 150, 170, 230, 250, 310])
        finally:
            self.disk = original
        self.assertEqual(rows[len(BANNER):len(BANNER) + 4], ['/> echo hi', 'hi', '/> cat zeta.txt', 'Z'])
        self.assertIn('/> cat alp^C', rows)
        self.assertIn('alpha.txt   alpine.txt', rows)
        self.assertIn('/> cat /bin/^C', rows)

    def test_more_pages(self):
        # more shows a page, waits for a key and ends at the end of the text; it reads a
        # file or a pipe, and just copies when STDOUT is redirected.
        original = self.disk
        try:
            vol = fs2.Volume(bytearray(self.disk))
            vol.put('/n.txt', ''.join(f'line {i}\n' for i in range(1, 11)).encode(), mode=0x24)
            self.disk = bytes(vol.img)
            rows = self.screen('more -n 4 n.txt\\n', ' ', '\\n', 'q', 'cat n.txt | more -n 3 > c.txt\\n',
                               'cat c.txt\\n', step=25)
        finally:
            self.disk = original
        shown = rows[len(BANNER):]
        self.assertEqual(shown[:5], ['/> more -n 4 n.txt', 'line 1', 'line 2', 'line 3', 'line 4'])
        self.assertIn('line 8', shown)  # the space key paged on
        self.assertIn('line 9', shown)  # Enter went on by one row
        self.assertNotIn('line 10', shown[:20])  # q quit before it
        self.assertEqual(shown[-11:-1], [f'line {i}' for i in range(1, 11)])  # cat c.txt: a plain copy

    def test_waxinfo(self):
        # §10.3 waxinfo: v2, v3 and v4 files on the disk, output redirected to
        # files so that long listings are compared whole.
        sys.path.insert(0, str(ROOT / 'tools/wax'))
        import wax
        import wax3
        import wax4
        v2 = wax.pack(0x100, 0, [(0x100, bytes(8)), (0x10000, bytes(4))])
        v3 = wax3.build('wal', image_id='demo.lib', abi_major=2, abi_minor=3,
                        blocks=[wax3.Block(0, bytes(16), perm=wax3.PERM_RX),
                                wax3.Block(16, bytes(16), perm=wax3.PERM_RW)],
                        deps=[wax3.Dependency('fnd', 1, 4)],
                        exports=[wax3.Export('f', wax3.FUNCTION, 0, 8, 'fn(u32)->u32'),
                                 wax3.Export('g', wax3.OBJECT, 16, 4)],
                        imports=[wax3.Import(0, 'fnd_exit', wax3.FUNCTION, 24, 0, 'fn(i32)->void')]).data
        v4 = wax4.build('wal', image_id='demo.four', text=wax4.Segment(bytes(64)),
                        data=wax4.Segment(bytes(32), memory_size=64),
                        deps=[wax4.Dependency('fnd', 1, 4)],
                        exports=[wax4.Export('f', wax4.FUNCTION, wax4.DATA, 0, 8, 'fn(u32,...)->u32')],
                        imports=[wax4.Import(0, 'fnd_exit', wax4.FUNCTION, 0, 'fn(i32)->void', flags=wax4.WEAK)],
                        relocs=[wax4.Reloc(0, wax4.RELOC_TEXT), wax4.Reloc(4, wax4.RELOC_DATA),
                                wax4.Reloc(8, wax4.RELOC_IMPORT, 0)],
                        init=[0], metadata={'app.name': 'Demo', 'app.version': '1.2'}).data
        original = self.disk
        try:
            vol = fs2.Volume(bytearray(self.disk))
            for name, data in (('v2.wax', v2), ('v3.wal', v3), ('v4.wal', v4), ('bad.bin', b'hello world')):
                vol.put('/' + name, bytes(data), mode=0x24)
            self.disk = bytes(vol.img)
            rows = self.screen('waxinfo -a /v2.wax > /o2.txt\\n', 'waxinfo -a /v3.wal > /o3.txt\\n',
                               'waxinfo -a /v4.wal > /o4.txt\\n', 'waxinfo -s /lib/fnd.1.wal > /fnd.txt\\n',
                               'waxinfo /bin/echo.wax > /echo.txt\\n',
                               'waxinfo bad.bin\\n', 'waxinfo nope\\n', 'waxinfo -z a\\n', 'waxinfo\\n', step=20)
        finally:
            self.disk = original
        self.assertEqual(rows[-9:], [
            '/> waxinfo bad.bin', 'waxinfo: bad.bin: not a WAX file',
            '/> waxinfo nope', 'waxinfo: nope: not found (-10)',
            '/> waxinfo -z a', 'usage: waxinfo [-ahlSdsrmDx] path...',
            '/> waxinfo', 'usage: waxinfo [-ahlSdsrmDx] path...', '/>'])
        vol = fs2.Volume(bytearray((self.last_run / 'disk.img').read_bytes()), allow_dirty=True)

        def text(path):
            return vol.read(vol.resolve(path)).decode('utf-8')

        self.assertIn('  WAX v2 executable, arch 1, 100 bytes\n', text('/o2.txt'))
        self.assertIn('Blocks (2):\n  Address     Size        Offset\n'
                      '  0x00000100  0x00000008  0x00000058\n'
                      '  0x00010000  0x00000004  0x00000060\n', text('/o2.txt'))
        v3_text = text('/o3.txt')
        for line in ('  WAL v3 library, arch 1, %d bytes' % len(v3), '  Image:        demo.lib 2.3',
                     '  0x00000010  0x00000010  0x00000010  0x0000017C  RW-  4',
                     '  OBJ  0x00000010  0x00000004  g',
                     '  FUNC 0x00000018  0x00000000  fnd: fnd_exit fn(i32)->void'):
            self.assertIn(line + '\n', v3_text)
        self.assertEqual(text('/o4.txt'), '\n'.join([
            'File: /v4.wal',
            '  WAL v4 library, arch 1, %d bytes' % len(v4),
            '  Call ABI:     2',
            '  Image:        demo.four 1.0',
            '  OS ABI:       foundation 1.0+',
            '',
            'Sections (9):',
            '  Type      Req Offset      Size        Entry Count',
            '  INFO       R  0x000000F8  0x00000030     48 1',
            '  STRINGS    R  0x00000128  0x00000044      1 68',
            '  SEGMENTS   R  0x0000016C  0x00000040     32 2',
            '  DEPENDS    R  0x000001AC  0x00000010     16 1',
            '  EXPORTS    R  0x000001BC  0x00000018     24 1',
            '  IMPORTS    R  0x000001D4  0x00000018     24 1',
            '  RELOCS     R  0x000001EC  0x00000018      8 3',
            '  INIT       R  0x00000204  0x00000004      4 1',
            '  METADATA   -  0x00000208  0x0000002C      1 44',
            '',
            'Segments (2):',
            '  Kind Perm MemSize     RawSize     Stored      Offset      Align Codec',
            '  TEXT R-X  0x00000040  0x00000040  0x00000040  0x00000234      4 none',
            '  DATA RW-  0x00000040  0x00000020  0x00000020  0x00000274      4 none',
            '',
            'Dependencies (1):',
            '  [0] fnd 1.4+',
            '',
            'INIT (1):',
            '  DATA+0x00000000',
            '',
            'Exports (1):',
            '  Kind Seg  Value       Size        Name / signature',
            '  FUNC DATA 0x00000000  0x00000008  f fn(u32,...)->u32',
            '',
            'Imports (1):',
            '  #    Kind Size        Library: name / signature',
            '     0 FUNC 0x00000000  fnd: fnd_exit fn(i32)->void [weak]',
            '',
            'Relocations (3):',
            '  Offset           Kind',
            '  DATA+0x00000000  TEXT',
            '  DATA+0x00000004  DATA',
            '  DATA+0x00000008  IMPORT #0 fnd_exit',
            '',
            'Metadata:',
            '  app.name = Demo',
            '  app.version = 1.2',
            '']))
        # Real images from the build: every export of fnd, and echo's identity.
        fnd = wax4.read((self.work / 'root/lib/fnd.1.wal').read_bytes())
        fnd_text = text('/fnd.txt')
        self.assertIn('Exports (%d):\n' % len(fnd.exports), fnd_text)
        for export in fnd.exports:
            self.assertIn('  FUNC DATA 0x%08X  0x00000008  %s %s\n' % (export.value, export.name, export.signature),
                          fnd_text)
        echo = wax4.read((self.work / 'root/bin/echo.wax').read_bytes())
        self.assertIn('  Image:        foundation.echo 1.0\n  OS ABI:       foundation 1.0+\n'
                      '  Entry:        TEXT+0x%08X\n  Stack:        0x%08X\n' % (echo.entry, echo.stack_size),
                      text('/echo.txt'))
        self.assertIn('Dependencies (1):\n  [0] fnd 1.%d+\n' % echo.deps[0].min_minor, text('/echo.txt'))


if __name__ == '__main__':
    unittest.main()
