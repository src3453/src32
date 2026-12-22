"""Boot Linux from an IDC disk through the BIOS and the boot sector (tools/linux/boot).

Needs SRC32_LINUX_IMAGE (arch/src32/boot/Image), SRC32_LINUX_DISK for the ext4 root
(a disk made by make-disk.sh; copies are used) and src32_testbench; skips otherwise.
Skipped is not passed.
"""
import os
import pathlib
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
import mkdisk
import run

IMAGE = os.environ.get("SRC32_LINUX_IMAGE")
DISK = os.environ.get("SRC32_LINUX_DISK")
BENCH = pathlib.Path(run.testbench())
FRAMES = 1500  # 120 frames of POST, the HDD read (~1 s) and the boot


class AssembleTests(unittest.TestCase):
    def test_boot_sector_has_signature_and_header_layout(self):
        disk = mkdisk.build(b"\x01" * 1000)
        self.assertEqual(disk[510:512], b"\x55\xaa")
        self.assertEqual(disk[512:520], b"LNXB\0\0\0\1")
        self.assertEqual(int.from_bytes(disk[520:524], "big"), 1000)
        self.assertEqual(len(disk), 1024 + 1024)

    def test_root_partition_is_in_the_mbr(self):
        disk = mkdisk.build(b"\x01" * 1000, root_bytes=b"\x02" * 4096)
        entry = disk[446:462]
        self.assertEqual((entry[0], entry[4]), (0x80, 0x83))
        self.assertEqual(int.from_bytes(entry[8:12], "little"), mkdisk.ROOT_LBA)
        self.assertEqual(int.from_bytes(entry[12:16], "little"), 8)
        self.assertEqual(disk[510:512], b"\x55\xaa")
        self.assertEqual(disk[mkdisk.ROOT_LBA * 512:], b"\x02" * 4096)
        self.assertEqual(disk[:446], mkdisk.build(b"\x01" * 1000)[:446])

    def test_swap_partition_follows_the_root_and_is_formatted(self):
        disk = mkdisk.build(b"\x01" * 1000, root_bytes=b"\x02" * 4096, swap_mib=1)
        entry = disk[462:478]
        start = int.from_bytes(entry[8:12], "little")
        self.assertEqual((entry[0], entry[4]), (0, 0x82))
        self.assertEqual(start, mkdisk.ROOT_LBA + mkdisk.ALIGN)
        self.assertEqual(int.from_bytes(entry[12:16], "little"), 2048)
        area = disk[start * 512:]
        self.assertEqual(len(area), 1 << 20)
        self.assertEqual(area[1024:1036], bytes.fromhex("00000001000000ff00000000"))
        self.assertEqual(area[4086:4096], b"SWAPSPACE2")

    def test_swap_needs_a_root_partition(self):
        with self.assertRaises(ValueError):
            mkdisk.build(b"\x01", swap_mib=1)

    def test_rejects_an_image_the_loader_cannot_take(self):
        with self.assertRaises(ValueError):
            mkdisk.build(bytes(mkdisk.MAX_IMAGE + 1))


@unittest.skipUnless(IMAGE and pathlib.Path(IMAGE).exists() and BENCH.exists(),
                     "set SRC32_LINUX_IMAGE and build src32_testbench")
class DiskBootTests(unittest.TestCase):
    def boot(self, disk, cpu="pipeline", frames=FRAMES):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "linux.img"
            path.write_bytes(disk)
            return run.boot("unused", frames=frames, cpu=cpu, disks=[path], bios=True)[0]

    def test_boots_from_disk_on_every_cpu(self):
        disk = mkdisk.build(pathlib.Path(IMAGE).read_bytes())
        for cpu in ("scalar", "cached", "pipeline"):
            with self.subTest(cpu=cpu):
                out = self.boot(disk, cpu)
                self.assertIn("Run /init as init process", out)

    def test_bad_header_halts_in_the_boot_sector(self):
        disk = bytearray(mkdisk.build(pathlib.Path(IMAGE).read_bytes()))
        disk[512] ^= 0xFF  # the magic
        self.assertNotIn("Linux version", self.boot(bytes(disk), frames=300))


@unittest.skipUnless(DISK and pathlib.Path(DISK).exists() and BENCH.exists(),
                     "set SRC32_LINUX_DISK and build src32_testbench")
class Ext4RootTests(unittest.TestCase):
    def test_root_is_ext4_and_keeps_writes_on_every_cpu(self):
        write = ("grep ' / ' /proc/mounts\ndd if=/dev/urandom of=/root/data bs=1k count=300 2>/dev/null\n"
                 "md5sum /root/data > /root/sum; mkdir /root/d; ln /root/data /root/d/hard\npoweroff\n")
        check = "cd /root && md5sum -c sum; md5sum /bin/busybox >/dev/null && echo READ-$((40+2))\npoweroff\n"
        for cpu in ("scalar", "cached", "pipeline"):
            with self.subTest(cpu=cpu), tempfile.TemporaryDirectory() as tmp:
                after = pathlib.Path(tmp) / "after.img"
                first = run.boot("unused", frames=6000, inputs=[(2400, write)], cpu=cpu, disks=[DISK],
                                 disk_out=after, bios=True)[0]
                self.assertRegex(first, r"/dev/(root|idc0p1) / ext4 rw")
                second = run.boot("unused", frames=6000, inputs=[(2400, check)], cpu=cpu, disks=[after],
                                  bios=True)[0]
                self.assertIn("/root/data: OK", second)
                self.assertIn("READ-42", second)
                for out in (first, second):
                    self.assertNotRegex(out, r"EXT4-fs (error|warning)|recovery complete|Oops|BUG:|WARNING:")


if __name__ == "__main__":
    unittest.main()
