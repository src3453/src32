"""Boot SRC32 Linux with BusyBox as init and run tools/linux/musl/selftest.sh.

Needs SRC32_LINUX_BB_IMAGE (a kernel Image whose initramfs came from
tools/linux/musl/make-rootfs.sh with SELFTEST=.../selftest.sh) and
src32_testbench; skips otherwise. Skipped is not passed.
"""
import os
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
import run

IMAGE = os.environ.get("SRC32_LINUX_BB_IMAGE")
BENCH = pathlib.Path(run.testbench())

# What selftest.sh must print. The values are computed by hand, so a wrong
# big-endian conversion in musl or in BusyBox shows up here.
EXPECTED = {
    "echo": "hello world",
    "expr": "42",
    "arith": "463",
    "printf": "00042|ff|str| 3.14",
    "pipe": "ABC",
    "sed": "f00",
    "awk": "12 0.75",
    "sort": "a b c",
    "grep": "2",
    "md5": "900150983cd24fb0d6963f7d28e17f72 -",
    "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad -",
    "basename": "c /a/b",
    "seq": "1 2 3 4 5",
    "loop": "4950",
    "file": "data",
    "tar": "x",
    "gzip": "compress me",
    "proc": "Linux",
    "uname": "src32 Linux",
    "date": "1970-01-02",
    "sleep": "slept",
    "fork": "sub rc=3",
}


def results(out):
    found = {}
    for line in out.splitlines():
        if line.startswith("BBTEST ") and ": " in line:
            key, value = line[7:].split(": ", 1)
            found[key] = value.strip()
    return found


@unittest.skipUnless(IMAGE and pathlib.Path(IMAGE).exists() and BENCH.exists(),
                     "set SRC32_LINUX_BB_IMAGE and build src32_testbench")
class BusyBoxTests(unittest.TestCase):
    def test_selftest(self):
        for cpu in ("scalar", "pipeline"):
            with self.subTest(cpu=cpu):
                out, _ = run.boot(IMAGE, ram=64, frames=3000, cpu=cpu)
                self.assertIn("BBTEST DONE", out)
                found = results(out)
                for key, value in EXPECTED.items():
                    self.assertEqual(found.get(key), value, key)


if __name__ == "__main__":
    unittest.main()
