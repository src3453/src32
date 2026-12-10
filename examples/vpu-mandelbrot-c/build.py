"""Builds the CPU vs VPU Mandelbrot demo: shaders/*.{vsh,fsh} -> .inc, then main.c -> .wax.

    python examples/vpu-mandelbrot-c/build.py [--clang PATH] [-o OUT.wax]

Run from anywhere. The default output is target/vpu-mandelbrot/vpu_mandelbrot.wax, with a
config.yaml (`gpu_timing: rtl`) beside it unless one is already there.
"""
import argparse
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / 'tools' / 'vpu'))
import vpuasm  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--clang')
    ap.add_argument('-o', '--output', default=str(ROOT / 'target' / 'vpu-mandelbrot' / 'vpu_mandelbrot.wax'))
    args = ap.parse_args()
    out = Path(args.output)
    gen = out.parent / 'gen'
    gen.mkdir(parents=True, exist_ok=True)
    for source in sorted((HERE / 'shaders').glob('*.[vf]sh')):
        rc = vpuasm.main([str(source), '--format', 'c', '-o', str(gen / (source.name.replace('.', '_') + '.inc'))])
        if rc:
            return rc
    command = [sys.executable, str(ROOT / 'tools/llvm-src32/driver.py'),
               str(HERE / 'main.c'),
               str(ROOT / 'sdk/cpt32/src/vpu.c'), str(ROOT / 'sdk/cpt32/src/irqc.c'),
               str(ROOT / 'sdk/cpt32/src/print.c'),
               '-I', str(ROOT / 'sdk/cpt32/include'), '-I', str(gen), '-O1', '-o', str(out)]
    if args.clang:
        command += ['--clang', args.clang]
    subprocess.run(command, check=True)
    # Without the timing model a VPU draw takes no guest time (doc/spec_gpu_timing.md).
    config = out.parent / 'config.yaml'
    if not config.exists():
        config.write_text('gpu_timing: rtl\n', encoding='utf-8')
    print(out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
