#!/usr/bin/env python3
"""Run sgc_cases.py on the RTL sgc_commands (Icarus) and print cycles per case."""
import argparse, json, os, shutil, subprocess, sys
from pathlib import Path
import sgc_cases

RTL = Path(os.environ.get('SRC32_RTL', Path.home() / 'OneDrive/Documents/cpt32_real/src32-sv'))
OSS = Path(os.environ.get('OSS_CAD_SUITE', Path.home() / 'Downloads/oss-cad-suite'))

def tool(name):
    for d in (OSS / 'bin', ):
        for ext in ('', '.exe'):
            if (d / (name + ext)).is_file(): return str(d / (name + ext))
    return shutil.which(name) or name

def run(ack, stall, out):
    out.mkdir(parents=True, exist_ok=True)
    cs = sgc_cases.cases()
    hexw = []
    for _, _, words in cs: hexw += [len(words)] + words
    (out / 'sgc_cases.hex').write_text(''.join(f'{v & 0xffffffff:08x}\n' for v in hexw))
    sim = out / 'sgc.vvp'
    env = dict(os.environ, PATH=os.pathsep.join([str(OSS / 'bin'), str(OSS / 'lib'), os.environ['PATH']]))
    here = Path(__file__).parent
    subprocess.run([tool('iverilog'), '-g2012', '-s', 'tb_sgc_timing', '-o', sim,
                    RTL / 'soc/sgc_commands.sv', RTL / 'soc/sgc_ellipse.sv', here / 'tb_sgc_timing.sv'],
                   check=True, env=env)
    subprocess.run([tool('vvp'), '-n', sim, f'+out={out.as_posix()}', f'+ncases={len(cs)}',
                    f'+ack={ack}', f'+stall={stall}'], check=True, env=env)
    rows = (out / 'sgc_cycles.txt').read_text().split('\n')
    res = []
    for (label, meta, words), line in zip(cs, rows):
        cyc, pix = map(int, line.split())
        res.append(dict(label=label, words=words, cycles=cyc, pixels=pix, **meta))
    return res

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--ack', type=int, default=1)
    ap.add_argument('--stall', type=int, default=0)
    ap.add_argument('--out', type=Path, default=Path('build/sgc'))
    ap.add_argument('--json', type=Path)
    a = ap.parse_args()
    res = run(a.ack, a.stall, a.out)
    for r in res: print({k: v for k, v in r.items() if k != 'words'})
    if a.json: a.json.write_text(json.dumps(res, indent=1))
