"""CGE feasibility benchmark (doc/spec_CGE.md section 3.3): the representative
kernels in C and in Rust (over the cge crate), reusing the bench-c-rust runner.

    python examples/bench-cge/run.py [--c-opt 2] [--rust-opt 2] [--cpu pipeline] [--json OUT]
"""
from __future__ import annotations

import importlib.util
from pathlib import Path
import struct
import sys

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("bench_c_rust_run", HERE.parent / "bench-c-rust" / "run.py")
base = importlib.util.module_from_spec(spec)
sys.modules["bench_c_rust_run"] = base
spec.loader.exec_module(base)

M = 0xFFFFFFFF


def s32(v: int) -> int:
    v &= M
    return v - (1 << 32) if v & 0x80000000 else v


def reference() -> dict[str, int]:
    out = {}
    nums = base.lcg(1)
    sp = []
    for _ in range(256):
        x = ((next(nums) >> 16) % 320) << 16
        y = ((next(nums) >> 16) % 240) << 16
        vx = ((next(nums) >> 28) - 8) * 16384
        vy = ((next(nums) >> 28) - 8) * 16384
        sp.append([s32(x), s32(y), vx, vy])
    h = 0
    w, ht = 320 << 16, 240 << 16
    for i, (x, y, vx, vy) in enumerate(sp):
        x, y = s32(x + vx), s32(y + vy)
        if x < 0 or x >= w:
            vx = -vx
            x = s32(x + vx)
        if y < 0 or y >= ht:
            vy = -vy
            y = s32(y + vy)
        w0 = (((x >> 16) & 0xFFFF) << 16) | ((y >> 16) & 0xFFFF)
        w1 = (i << 8) | (i & 7)
        w2 = (y >> 16) & M
        h = (((((h * 31 + w0) & M) * 31 + w1) & M) * 31 + w2) & M
    out["sprites"] = h

    nums = base.lcg(2)
    boxes = []
    for _ in range(256):
        x = (next(nums) >> 16) % 300
        y = (next(nums) >> 16) % 220
        bw = 4 + (next(nums) >> 16) % 30
        bh = 4 + (next(nums) >> 16) % 30
        boxes.append((x, y, x + bw, y + bh))
    out["aabb"] = sum(
        1 for i, a in enumerate(boxes) for b in boxes[i + 1:]
        if a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3])

    nums = base.lcg(3)
    raw = [(next(nums) >> 16) - 32768 for _ in range(65 * 16)]
    v = raw[:16]
    h = 0
    for i in range(1, 65):
        m = raw[i * 16:(i + 1) * 16]
        for r in range(4):
            for c in range(4):
                acc = sum(v[r * 4 + k] * m[k * 4 + c] for k in range(4)) >> 16
                bits = struct.unpack(">I", struct.pack(">f", s32(acc) / 65536.0))[0]
                h = (h * 31 + bits) & M
    out["mat4"] = h
    return out


_run_tool = base.run_tool


def run_tool(command, env=None, verbose=False):
    # cge uses `alloc` (Vec in entity/collide), so the Rust build needs core,alloc.
    if any(part.endswith("cargo_src32.py") for part in command):
        command = [*command[:2], "--build-std", "core,alloc", *command[2:]]
    return _run_tool(command, env=env, verbose=verbose)


base.run_tool = run_tool
base.HERE = HERE
base.KERNELS = ("sprites", "aabb", "mat4")
base.reference = reference

if __name__ == "__main__":
    raise SystemExit(base.main())
