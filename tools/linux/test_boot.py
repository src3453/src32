"""Boot a SRC32 Linux image and run its self test.

Needs SRC32_LINUX_IMAGE (arch/src32/boot/Image built with tools/linux/build.sh)
and src32_testbench; skips otherwise. Skipped is not passed.
"""
import os
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
import run

IMAGE = os.environ.get("SRC32_LINUX_IMAGE")
BENCH = pathlib.Path(run.testbench())


@unittest.skipUnless(IMAGE and pathlib.Path(IMAGE).exists() and BENCH.exists(),
                     "set SRC32_LINUX_IMAGE and build src32_testbench")
class BootTests(unittest.TestCase):
    def boot(self, cpu, inputs=()):
        out, _ = run.boot(IMAGE, ram=64, frames=900, inputs=inputs, cpu=cpu)
        return out

    def test_self_test(self):
        for cpu in ("scalar", "cached", "pipeline"):
            with self.subTest(cpu=cpu):
                self.assertIn("SELF TEST PASSED", self.boot(cpu))

    def test_shell(self):
        out = self.boot("pipeline", [(700, "uname\n")])
        self.assertIn("src32", out.split("SELF TEST PASSED", 1)[-1])


if __name__ == "__main__":
    unittest.main()
