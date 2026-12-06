#!/usr/bin/env python3
"""Cycle counts of the RTL VPU: geometry program and shaded rasterizer."""
import argparse, json, os, shutil, subprocess, sys
from pathlib import Path

RTL = Path(os.environ.get('SRC32_RTL', Path.home() / 'OneDrive/Documents/cpt32_real/src32-sv'))
OSS = Path(os.environ.get('OSS_CAD_SUITE', Path.home() / 'Downloads/oss-cad-suite'))
ONE = 65536

def tool(name):
    for ext in ('', '.exe'):
        if (OSS / 'bin' / (name + ext)).is_file(): return str(OSS / 'bin' / (name + ext))
    return shutil.which(name) or name

def triangle_words(pts, color=(1, 1, 1, 1), uvs=((0, 0), (1, 0), (0, 1))):
    words = []
    for (x, y), (u, v) in zip(pts, uvs):
        words += [x * ONE, y * ONE, ONE // 2, ONE, *(int(c * ONE) for c in color), int(u * ONE), int(v * ONE)]
    return words

MODES = [('flat', 0, 0), ('gouraud', 1, 0), ('tex_modulate', 1, 1), ('tex_decal', 0, 1), ('tex_gouraud', 2, 1)]

def shade_cases():
    out = []
    for s in (4, 8, 16, 32, 64):
        for name, mode, tex in MODES:
            pts = [(10, 10), (10 + s, 10), (10, 10 + s)]
            out.append(dict(label=f'{name}_{s}', mode=name, size=s, bbox=(s + 1) ** 2,
                            words=triangle_words(pts, color=(1, .5, .25, 1)) + [mode, tex, (16 << 16) | 16]))
    out.append(dict(label='offscreen', mode='flat', size=0, bbox=0,
                    words=triangle_words([(-50, -50), (-20, -50), (-50, -20)]) + [0, 0, (1 << 16) | 1]))
    return out

def geo_cases():
    sys.path.insert(0, str(RTL / 'scripts'))
    from run_vpu_geometry import fixtures
    names, rows = fixtures()
    cases = list(zip(names, rows))
    byname = dict(cases)
    # Light-count sweep on the lit Gouraud and lit flat cases (light l = copy of light 0).
    for tag, base in (('gouraud', 'point_light_specular_1'), ('flat', 'point_light_specular_0')):
        for k in (1, 2, 3, 4, 6, 8):
            m = list(byname[base])
            for l in range(8):
                m[512 + l * 16:528 + l * 16] = m[512:528] if l < k else [0] * 16
            cases.append((f'lights_{tag}_{k}', m))
    return cases

def run(tex_ack, out, plane=False):
    out.mkdir(parents=True, exist_ok=True)
    sc = shade_cases(); gc = geo_cases()
    (out / 'shade_cases.hex').write_text(''.join(f'{w & 0xffffffff:08x}\n' for c in sc for w in c['words']))
    for i, (_, m) in enumerate(gc):
        (out / f'geo_{i}.hex').write_text(''.join(f'{(v + 2**32) % 2**32:08x}\n' for v in (list(m) + [0] * 2048)[:2048]))
    env = dict(os.environ, PATH=os.pathsep.join([str(OSS / 'bin'), str(OSS / 'lib'), os.environ['PATH']]))
    sim = out / 'vpu.vvp'
    shader = 'vpu_plane_raster.sv' if plane else 'vpu_shaded_raster.sv'
    srcs = [RTL / 'soc' / f for f in ('vpu_geometry.sv', 'vpu_geometry_ram.sv', 'vpu_math.sv', 'vpu_unsigned_div.sv',
                                      'vpu_raster.sv', shader, 'vpu_rgb555.sv')]
    tb = Path(__file__).parent / 'tb_vpu_timing.sv'
    if plane:  # same testbench, plane-equation shader
        tb = out / 'tb_vpu_timing_plane.sv'
        tb.write_text((Path(__file__).parent / 'tb_vpu_timing.sv').read_text().replace('vpu_shaded_raster shade', 'vpu_plane_raster shade'))
    subprocess.run([tool('iverilog'), '-g2012', '-I', RTL / 'soc', '-s', 'tb_vpu_timing', '-o', sim, *srcs, tb], check=True, env=env)
    subprocess.run([tool('vvp'), '-n', sim, f'+out={out.as_posix()}', f'+ngeo={len(gc)}', f'+nshade={len(sc)}',
                    f'+tex_ack={tex_ack}'], check=True, env=env)
    state = subprocess.run([tool('iverilog'), '-g2012', '-s', 'tb_vpu_state_timing', '-o', out / 'state.vvp',
                            RTL / 'soc/vpu_state_commands.sv', RTL / 'soc/vpu_f32_to_fixed.sv',
                            Path(__file__).parent / 'tb_vpu_state_timing.sv'], check=True, env=env)
    text = subprocess.run([tool('vvp'), '-n', out / 'state.vvp'], check=True, env=env, capture_output=True, text=True).stdout
    res = dict(shade=[], geometry=[], state=[])
    for line in text.splitlines():
        if line.startswith('STATE'):
            f = dict(kv.split('=') for kv in line.split()[1:])
            res['state'].append(dict(opcode=int(f['op'], 16), length=int(f['len']), cycles=int(f['cycles'])))
    for c, line in zip(sc, (out / 'shade_cycles.txt').read_text().split('\n')):
        cyc, pix, err = map(int, line.split())
        res['shade'].append(dict(label=c['label'], mode=c['mode'], size=c['size'], bbox=c['bbox'], cycles=cyc, pixels=pix, error=err))
    for (name, _), line in zip(gc, (out / 'geo_cycles.txt').read_text().split('\n')):
        cyc, vc, err = map(int, line.split())
        res['geometry'].append(dict(label=name, cycles=cyc, vertices=vc, error=err))
    return res

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--tex-ack', type=int, default=1)
    ap.add_argument('--out', type=Path, default=Path('build/vpu'))
    ap.add_argument('--json', type=Path)
    ap.add_argument('--plane', action='store_true', help='measure vpu_plane_raster instead of vpu_shaded_raster')
    a = ap.parse_args()
    r = run(a.tex_ack, a.out, a.plane)
    for k in ('shade', 'geometry', 'state'):
        for row in r[k]: print(row)
    if a.json: a.json.write_text(json.dumps(r, indent=1))
