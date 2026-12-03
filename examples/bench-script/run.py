"""CGE phase 5 (doc/spec_CGE.md): Lua 5.5 against PikaPython 1.14 on Foundation.

    python examples/bench-script/run.py --lua-source DIR --newlib-source DIR [--cpu pipeline]

Builds the boot disk, Lua (tools/lua/build.py) and /bin/bench, runs every
kernel of kernels.py on src32_testbench and prints cycles per iteration. Two
more runs count the bytecode instructions per iteration: Lua with a count
hook, PikaPython with an instrumented copy of libpika. CLANG and
SRC32_TESTBENCH override executable discovery."""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools/fs2"))
import fs2  # noqa: E402
import kernels  # noqa: E402

CYCLES_PER_TICK = 480_000  # 48 MHz, 100 Hz kernel tick
FRAME_CYCLES = 800_000     # 60 Hz
LANGS = ("lua", "pika")
# Iterations per kernel (game: simulated frames), chosen so that each run
# takes on the order of 100 ticks or more.
ITERATIONS = {
    "lua": {"loop": 40000, "arith": 20000, "float": 5000, "call": 10000, "builtin": 10000,
            "array": 10000, "field": 20000, "alloc": 5000, "new": 5000, "game": 21},
    "pika": {"loop": 5000, "arith": 3000, "float": 3000, "call": 2000, "builtin": 100,
             "array": 2000, "field": 2000, "alloc": 100, "new": 50, "game": 3},
}
# game builds its 64 entities first: it is timed as the difference between two
# frame counts, GAME_BASE and ITERATIONS[lang]["game"].
GAME_BASE = 1
# Iterations n of the instruction count runs (n and 2n).
COUNT_ITERATIONS = {"lua": {"game": 2}, "pika": {"game": 1, "builtin": 10, "alloc": 10, "new": 5}}
COUNT_DEFAULT = 100
SUFFIX = {"lua": "lua", "pika": "py"}


def run(command, **kwargs):
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8",
                            errors="replace", **kwargs)
    if result.returncode:
        raise SystemExit(f"failed: {' '.join(map(str, command))}\n{result.stdout}{result.stderr}")
    return result.stdout


def script(lang: str, name: str, n: int) -> str:
    body = kernels.KERNELS[name][0 if lang == "lua" else 1]
    return f"{body}\nprint(kernel({n}))\n"


def count_script(lang: str, name: str, n: int) -> str:
    body = kernels.KERNELS[name][0 if lang == "lua" else 1]
    if lang == "pika":
        return f"{body}\nprint(kernel({n}))\n"
    return (f"{body}\nlocal c = 0\ndebug.sethook(function() c = c + 1 end, '', 1)\n"
            f"local v = kernel({n})\ndebug.sethook()\nprint(v)\nprint(c)\n")


def load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build_counting_pika(work: Path, fnd: Path, clang: str | None) -> Path:
    """libpika whose VM counts executed bytecode instructions and prints
    "I <count>" after pika_run_file."""
    pika = load_module("pika_build", ROOT / "foundation/lib/pika/build.py")
    patched = work / "pika-count-src"
    patched.mkdir(parents=True, exist_ok=True)

    def patch(path: Path, old: str, new: str) -> Path:
        text = path.read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit(f"{path.name}: cannot instrument, {old!r} occurs {text.count(old)} times")
        out = patched / path.name
        out.write_text(text.replace(old, new), encoding="utf-8")
        return out

    head = "static int pikaVM_runInstructUnit(PikaObj* self,"
    vm_source = pika.CORE / "PikaVM.c"
    vm_text = vm_source.read_text(encoding="utf-8")
    start = vm_text.index(head)
    brace = vm_text.index("{", start)
    signature = vm_text[start:brace + 1]
    replacements = {
        vm_source: patch(vm_source, signature,
                         "uint32_t g_bench_instructions;\n" + signature + "\n    ++g_bench_instructions;"),
        pika.HERE / "pika.c": patch(
            pika.HERE / "pika.c", "    int32_t result = run_text(source);\n",
            "    extern uint32_t g_bench_instructions;\n"
            "    g_bench_instructions = 0;\n"
            "    int32_t result = run_text(source);\n"
            '    pika_platform_printf("I %d\\n", (int)g_bench_instructions);\n'),
    }
    original = pika.sources
    pika.sources = lambda: [replacements.get(path, path) for path in original()]
    return pika.build(work / "pika-count", fnd, clang, "-O1")


def build(args) -> dict:
    work = args.work
    boot = work / "boot"
    clang = ["--clang", args.clang] if args.clang else []
    run([sys.executable, str(ROOT / "foundation/boot/build.py"), str(boot),
         "--stop-ticks", str(args.stop_ticks), *clang])
    fnd = boot / "root/lib/fnd.1.wal"
    lua = work / "lua"
    run([sys.executable, str(ROOT / "tools/lua/build.py"), "--lua-source", str(args.lua_source),
         "--newlib-source", str(args.newlib_source), "--fnd-wal", str(fnd), "--out", str(lua), *clang])
    bench = work / "bench.wax"
    run([sys.executable, str(ROOT / "tools/llvm-src32/driver.py"), str(HERE / "bench.c"),
         "-I", str(ROOT / "sdk/cpt32/include"), "-I", str(ROOT / "foundation/include"),
         "-I", str(ROOT / "foundation/lib/fnd"), "-O1", "--wax3", "--page-align", "--image-id", "bench",
         "--import-wal", str(fnd), "--pie", "--user-stack-size", "0x4000", *clang, "-o", str(bench)])
    return {
        "image": boot / "foundation.wax",
        "disk": (boot / "foundation.img").read_bytes(),
        "lua": (lua / "lua.wax").read_bytes(),
        "bench": bench.read_bytes(),
        "pika-count": build_counting_pika(work, fnd, args.clang).read_bytes(),
        "sizes": {
            "lua.wax": (lua / "lua.wax").stat().st_size,
            "pika.wax": (boot / "root/bin/pika.wax").stat().st_size,
            "pika.1.wal": (boot / "root/lib/pika.1.wal").stat().st_size,
        },
    }


def session(args, built: dict, label: str, jobs: list[tuple[str, str, str]], extra=(), cpu=None) -> dict:
    """Boots Foundation once and runs jobs [(lang, file name, source)] with /bin/bench.
    Returns {file name: (output lines, ticks, exit code)}."""
    volume = fs2.Volume(bytearray(built["disk"]))
    volume.put("/bin/lua.wax", built["lua"], mode=0x3D)
    volume.put("/bin/bench.wax", built["bench"], mode=0x3D)
    for path, data in extra:
        volume.put(path, data, mode=0x3D)
    volume.mkdir("/bench")
    lines = []
    for lang, name, source in jobs:
        volume.put(f"/bench/{name}", source.encode(), mode=0x24)
        lines.append(f"/bin/{lang}.wax /bench/{name}\n")
    volume.put("/bench/list.txt", "".join(lines).encode(), mode=0x24)
    directory = args.work / f"run-{label}"
    shutil.rmtree(directory, ignore_errors=True)
    directory.mkdir(parents=True)
    (directory / "disk.img").write_bytes(bytes(volume.img))
    (directory / "config.yaml").write_text(
        "memory:\n  ram_mib: 16\n  vram_mib: 4\n"
        'disk:\n  - slot: 0\n    type: "hdd"\n    image: "disk.img"\n    read_only: false\n', encoding="utf-8")
    run([str(args.testbench), str(built["image"]), "42", "--cpu", cpu or args.cpu, "--frames", str(args.frames),
         "--allow-running", "--dump-pcg", "--type", "300=bench\\n"], cwd=directory, timeout=7200)
    result = fs2.Volume(bytearray((directory / "disk.img").read_bytes()))
    text = result.read(result.resolve("/bench/out.txt")).decode("utf-8", "replace")
    (directory / "out.txt").write_text(text, encoding="utf-8")
    done, pending = {}, []
    for line in text.splitlines():
        if line.startswith("T /bench/"):
            _, path, ticks, code = line.split()
            done[path.removeprefix("/bench/")] = (pending, int(ticks), int(code))
            pending = []
        else:
            pending.append(line.strip())
    if "DONE" not in pending:
        raise SystemExit(f"{label}: not finished within {args.frames} frames, see {directory / 'out.txt'}")
    return done


def value_of(done: dict, name: str, expected: int) -> None:
    output, _, code = done[name]
    if code != 0 or str(expected) not in output:
        raise SystemExit(f"{name}: expected {expected}, exit {code}, output {output}")


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--lua-source", type=Path, default=os.environ.get("SRC32_LUA_SOURCE"), required=False)
    p.add_argument("--newlib-source", type=Path, default=os.environ.get("SRC32_NEWLIB_SOURCE"), required=False)
    p.add_argument("--clang", default=os.environ.get("CLANG"))
    p.add_argument("--testbench", default=os.environ.get("SRC32_TESTBENCH"))
    p.add_argument("--cpu", default="pipeline", choices=("pipeline", "cached", "scalar"))
    p.add_argument("--work", type=Path, default=ROOT / "target/bench-script")
    p.add_argument("--stop-ticks", type=int, default=60000)
    p.add_argument("--frames", type=int, default=30000, help="testbench frame budget per boot (60 Hz)")
    p.add_argument("--json", type=Path)
    args = p.parse_args(argv)
    if not (args.lua_source and args.newlib_source):
        p.error("--lua-source and --newlib-source are required")
    args.lua_source = Path(args.lua_source).resolve()
    args.newlib_source = Path(args.newlib_source).resolve()
    args.work = args.work.resolve()
    if not args.testbench:
        suffix = ".exe" if os.name == "nt" else ""
        args.testbench = ROOT / "target/release" / ("src32_testbench" + suffix)
    args.work.mkdir(parents=True, exist_ok=True)
    built = build(args)

    results = {"cpu": args.cpu, "sizes": built["sizes"], "kernels": {}}
    for lang in LANGS:
        suffix = SUFFIX[lang]
        empty = "print(0)\n"
        jobs = [(lang, f"empty.{suffix}", empty)]
        jobs += [(lang, f"{name}.{suffix}", script(lang, name, n)) for name, n in ITERATIONS[lang].items()]
        jobs.append((lang, f"game0.{suffix}", script(lang, "game", GAME_BASE)))
        done = session(args, built, f"time-{lang}", jobs)
        base = done[f"empty.{suffix}"][1]
        results[f"{lang}_startup_ticks"] = base
        for name, n in ITERATIONS[lang].items():
            value_of(done, f"{name}.{suffix}", kernels.reference(name, n))
            ticks = done[f"{name}.{suffix}"][1]
            row = results["kernels"].setdefault(name, {}).setdefault(lang, {})
            if name == "game":
                value_of(done, f"game0.{suffix}", kernels.reference(name, GAME_BASE))
                setup = done[f"game0.{suffix}"][1]
                row.update(n=n, ticks=ticks, base_ticks=setup,
                           cycles=(ticks - setup) * CYCLES_PER_TICK / (n - GAME_BASE))
            else:
                row.update(n=n, ticks=ticks, cycles=(ticks - base) * CYCLES_PER_TICK / n)

        # Instruction counts: the difference between n and 2n iterations. They do
        # not depend on the CPU model, so these boots use the faster one.
        jobs, extra = [], []
        for name in ITERATIONS[lang]:
            n = COUNT_ITERATIONS[lang].get(name, COUNT_DEFAULT)
            for k in (1, 2):
                jobs.append((lang, f"{name}{k}.{suffix}", count_script(lang, name, n * k)))
        if lang == "pika":
            extra.append(("/lib/pika.1.wal", built["pika-count"]))
        done = session(args, built, f"count-{lang}", jobs, extra, cpu="cached")
        for name in ITERATIONS[lang]:
            n = COUNT_ITERATIONS[lang].get(name, COUNT_DEFAULT)
            counts = []
            for k in (1, 2):
                output = done[f"{name}{k}.{suffix}"][0]
                value_of(done, f"{name}{k}.{suffix}", kernels.reference(name, n * k))
                counts.append(int(output[-1].split()[-1]))
            results["kernels"][name][lang]["instructions"] = (counts[1] - counts[0]) / n

    print(f"--cpu {args.cpu}; cycles of the 48 MHz clock per iteration (game: per frame of 64 entities)\n")
    print("| kernel | Lua cycles | Lua instr | Lua cycles/instr | Pika cycles | Pika instr | Pika cycles/instr | Pika/Lua |")
    print("|---|" + "--:|" * 7)
    for name, row in results["kernels"].items():
        cells = []
        for lang in LANGS:
            r = row[lang]
            per = r["cycles"] / r["instructions"] if r["instructions"] else 0
            cells += [f"{r['cycles']:,.0f}", f"{r['instructions']:,.1f}", f"{per:,.0f}"]
        print(f"| {name} | {' | '.join(cells)} | {row['pika']['cycles'] / row['lua']['cycles']:.1f} |")
    print()
    for lang in LANGS:
        game = results["kernels"]["game"][lang]["cycles"]
        print(f"{lang}: game frame {game:,.0f} cycles = {game / FRAME_CYCLES:.2f} frames of 60 Hz; "
              f"startup {results[f'{lang}_startup_ticks'] * 10} ms")
    print(", ".join(f"{name} {size:,} bytes" for name, size in results["sizes"].items()))
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(results, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
