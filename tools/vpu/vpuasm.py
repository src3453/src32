"""VPU v2 shader assembler and disassembler (doc/spec_VPU.md §11.2–11.3).

    python tools/vpu/vpuasm.py prog.vsh -o prog.bin       # stage word, count, code (big-endian)
    python tools/vpu/vpuasm.py prog.fsh --format c        # C array for SHADER_UPLOAD
    python tools/vpu/vpuasm.py -d prog.bin                # disassemble

Source syntax (one instruction per line, `;` or `#` comments):

    .vs                 ; or `.fs`, or `.fs fp16`
    dp4 o0.x, v0, c0
    mad_sat r1.xyz, -v1.yzxw, |c4|, r0
    mad_sat.h r1.xyz, v1, c4, r0   ; .h = the v2.1 H flag
    tex o0, v1, s2      ; txb / txl take the LOD from the source's w
    pk8 r1, v1          ; v2.1 packed FP16 / 8-bit colour ops
    kil r0
    end                 ; optional, must be last

VSIv2 (`.vs vsi2`, `.fs vsi2 fp16`, spec §11.14) adds control flow and `ldc`:

    iflt r0.x, c0.x     ; ifge / ifeq / ifne
    else
    endif
    loop 8, c2.x        ; at most 8 iterations; the count source is optional
    brk                 ; brklt a, b ... and cont / contlt a, b ...
    endloop
    ldc r1, c16, r0.x   ; r1 = c[clamp(16 + floor(r0.x), 0, 255)]

Registers are v (input), c (constant), r (temporary), o (output). A destination
takes an optional write mask (`.xz`), a source an optional swizzle of one or four
components (`.x` = `.xxxx`), `-` for negate and `|...|` for abs (negate applies
after abs). The checks are those of SHADER_UPLOAD, so a program this tool accepts
is accepted by the VPU.
"""
import argparse
import re
import struct
import sys

OPS = {
    'nop': (0x00, 0), 'mov': (0x01, 1), 'add': (0x02, 2), 'mul': (0x03, 2), 'mad': (0x04, 3),
    'dp3': (0x05, 2), 'dp4': (0x06, 2), 'min': (0x07, 2), 'max': (0x08, 2), 'slt': (0x09, 2),
    'sge': (0x0A, 2), 'cmp': (0x0B, 3), 'frc': (0x0C, 1), 'flr': (0x0D, 1), 'rcp': (0x0E, 1),
    'rsq': (0x0F, 1), 'ex2': (0x10, 1), 'lg2': (0x11, 1), 'tex': (0x20, 1), 'kil': (0x21, 1),
    'txb': (0x22, 1), 'txl': (0x23, 1), 'end': (0x3F, 0),
    # VSIv2 (§11.14). The arity of `loop`, `brk` and `cont` is the maximum.
    'ldc': (0x12, 2), 'if': (0x30, 2), 'else': (0x31, 0), 'endif': (0x32, 0),
    'loop': (0x33, 1), 'endloop': (0x34, 0), 'brk': (0x35, 2), 'cont': (0x36, 2),
    # Packed FP16 (v2.1 §11.12).
    'pmov': (0x40, 1), 'padd': (0x41, 2), 'pmul': (0x42, 2), 'pmad': (0x43, 3),
    'pmin': (0x44, 2), 'pmax': (0x45, 2), 'pcmp': (0x46, 3), 'pslt': (0x47, 2),
    'pkh': (0x48, 2), 'uph0': (0x49, 1), 'uph1': (0x4A, 1),
    # 8-bit colour arithmetic (v2.1 §11.13).
    'pk8': (0x50, 1), 'up8': (0x51, 1), 'mul8': (0x52, 2), 'add8': (0x53, 2),
    'sub8': (0x54, 2), 'min8': (0x55, 2), 'max8': (0x56, 2), 'lrp8': (0x57, 3),
    'mad8': (0x58, 3), 'spa8': (0x59, 1), 'tex8': (0x5A, 1),
}
NAMES = {code: name for name, (code, _) in OPS.items()}
TEXTURE = {'tex', 'txb', 'txl', 'tex8'}
PACKED = set(range(0x40, 0x4B))
COLOR8 = set(range(0x50, 0x5B))
RAW = PACKED | COLOR8
HALF_OUTPUT = {'up8', 'uph0', 'uph1'}
CONTROL = {'if', 'else', 'endif', 'loop', 'endloop', 'brk', 'cont'}
CONDITIONS = ['', 'lt', 'ge', 'eq', 'ne']
NO_DST = {'nop', 'end', 'kil'} | CONTROL
BANKS = {'v': 0, 'c': 1, 'r': 2, 'o': 3}
BANK_NAMES = 'vcro'
COMP = 'xyzw'
LIMITS = {'vs': (128, 16, 9), 'fs': (64, 9, 2)}  # instructions, inputs, outputs
CONSTANTS, TEMPS, SAMPLERS, MAX_TEX = 256, 16, 4, 8
VSI2_LIMITS = {'vs': (256, 4096), 'fs': (128, 1024)}  # static, executed
VSI2_MAX_TEX_EXECUTED, VSI2_MAX_NESTING, VSI2_MAX_LOOPS = 32, 8, 4


class AsmError(Exception):
    pass


def _register(text, line):
    m = re.fullmatch(r'([vcro])(\d+)', text)
    if not m:
        raise AsmError(f'line {line}: bad register {text!r}')
    return BANKS[m.group(1)], int(m.group(2))


def _dst(text, line):
    m = re.fullmatch(r'([vcro]\d+)(?:\.([xyzw]+))?', text)
    if not m:
        raise AsmError(f'line {line}: bad destination {text!r}')
    bank, index = _register(m.group(1), line)
    mask = 0xF
    if m.group(2):
        comps = m.group(2)
        if list(comps) != sorted(set(comps), key=COMP.index):
            raise AsmError(f'line {line}: write mask must be in xyzw order')
        mask = sum(1 << COMP.index(c) for c in comps)
    return bank, index, mask


def _src(text, line):
    neg = text.startswith('-')
    if neg:
        text = text[1:]
    absolute = text.startswith('|') and text.endswith('|')
    if absolute:
        text = text[1:-1]
    m = re.fullmatch(r'([vcro]\d+)(?:\.([xyzw]{1,4}))?', text)
    if not m:
        raise AsmError(f'line {line}: bad source {text!r}')
    bank, index = _register(m.group(1), line)
    sw = m.group(2) or 'xyzw'
    if len(sw) == 1:
        sw *= 4
    elif len(sw) != 4:
        raise AsmError(f'line {line}: swizzle needs 1 or 4 components')
    swizzle = 0
    for c in sw:
        swizzle = swizzle << 2 | COMP.index(c)
    return bank << 30 | index << 22 | swizzle << 14 | neg << 13 | absolute << 12


def encode(op, dst, saturate, sampler, srcs, half=False):
    code, _ = OPS[op]
    w0 = code << 24 | saturate << 9 | sampler << 5 | half << 4
    if op not in NO_DST:
        bank, index, mask = dst
        enc = (mask & 1) << 3 | (mask & 2) << 1 | (mask & 4) >> 1 | (mask & 8) >> 3
        w0 |= bank << 22 | index << 14 | enc << 10
    words = [w0] + list(srcs) + [0] * (3 - len(srcs))
    return words


def _control(op, cond, operands, line):
    w0 = OPS[op][0] << 24 | cond << 21
    srcs = []
    if op == 'loop':
        if not 1 <= len(operands) <= 2 or not re.fullmatch(r'\d+', operands[0]) or not 1 <= int(operands[0]) <= 255:
            raise AsmError(f'line {line}: loop takes a maximum of 1 to 255 and an optional count')
        w0 |= int(operands[0]) << 16 | (len(operands) == 2) << 15
        srcs = [_src(o, line) for o in operands[1:]]
    else:
        arity = 2 if cond else 0
        if op == 'if' and not cond:
            raise AsmError(f'line {line}: if needs a condition (iflt, ifge, ifeq, ifne)')
        if len(operands) != arity:
            raise AsmError(f'line {line}: {op} takes {arity} source(s)')
        srcs = [_src(o, line) for o in operands]
    return [w0] + srcs + [0] * (3 - len(srcs))


def assemble(source):
    """Returns (stage_word, list of 32-bit words)."""
    stage = None
    precision = 0
    isa = 0
    words = []
    for n, raw in enumerate(source.splitlines(), 1):
        text = re.split(r'[;#]', raw, maxsplit=1)[0].strip()
        if not text:
            continue
        if text.startswith('.'):
            parts = text.split()
            if parts[0] not in ('.vs', '.fs') or stage is not None:
                raise AsmError(f'line {n}: expected one .vs or .fs directive')
            stage = parts[0][1:]
            for option in parts[1:]:
                if option == 'fp16' and not precision:
                    precision = 1
                elif option == 'vsi2' and not isa:
                    isa = 1
                else:
                    raise AsmError(f'line {n}: unknown option {option!r}')
            continue
        if stage is None:
            raise AsmError(f'line {n}: missing .vs or .fs')
        m = re.fullmatch(r'([a-z0-9]+)(_sat)?(\.h)?\s*(.*)', text)
        op, saturate, half, rest = m.group(1), bool(m.group(2)), bool(m.group(3)), m.group(4)
        cc = re.fullmatch(r'(if|brk|cont)(lt|ge|eq|ne)', op)
        cond = 0
        if cc:
            op, cond = cc.group(1), CONDITIONS.index(cc.group(2))
        if op not in OPS:
            raise AsmError(f'line {n}: unknown instruction {op!r}')
        if half and OPS[op][0] in RAW:
            raise AsmError(f'line {n}: .h is not allowed on {op}')
        operands = [o.strip() for o in rest.split(',')] if rest.strip() else []
        if op in CONTROL:
            if saturate or half:
                raise AsmError(f'line {n}: {op} takes no modifiers')
            words += _control(op, cond, operands, n)
            continue
        sampler = 0
        if op in TEXTURE:
            if not operands or not re.fullmatch(r's\d+', operands[-1]):
                raise AsmError(f'line {n}: {op} needs a sampler sN last')
            sampler = int(operands.pop()[1:])
        arity = OPS[op][1]
        dst = None
        if op not in NO_DST:
            if not operands:
                raise AsmError(f'line {n}: missing destination')
            dst = _dst(operands.pop(0), n)
        elif saturate:
            raise AsmError(f'line {n}: {op} has no destination to saturate')
        if saturate and OPS[op][0] in COLOR8:
            raise AsmError(f'line {n}: {op} is already saturated')
        if len(operands) != arity:
            raise AsmError(f'line {n}: {op} takes {arity} source(s)')
        words += encode(op, dst, saturate, sampler, [_src(o, n) for o in operands], half)
    if stage is None:
        raise AsmError('empty program')
    stage_word = (0 if stage == 'vs' else 1) | precision << 4 | isa << 8
    check(stage_word, words)
    return stage_word, words


def check(stage_word, words):
    """The static check of SHADER_UPLOAD; raises AsmError."""
    if stage_word & ~0xFFF or stage_word & 0xF > 1 or stage_word >> 8 > 1:
        raise AsmError('bad stage word')
    stage = 'vs' if stage_word & 0xF == 0 else 'fs'
    if stage_word >> 4 & 0xF not in (0, 1):
        raise AsmError('bad precision')
    limit, inputs, outputs = LIMITS[stage]
    vsi2 = stage_word >> 8 == 1
    if vsi2:
        limit = VSI2_LIMITS[stage][0]
    if not words or len(words) % 4:
        raise AsmError('program length')
    count = len(words) // 4
    if count > limit:
        raise AsmError(f'{count} instructions; the {stage} limit is {limit}')
    o0, tex = 0, 0
    blocks = []  # ['if', else seen] or ['loop', multiplier outside]
    times, executed, tex_executed = 1, 0, 0
    for k in range(count):
        w = words[k * 4:k * 4 + 4]
        name = NAMES.get(w[0] >> 24)
        if name is None:
            raise AsmError(f'instruction {k}: opcode')
        if name == 'end' and k != count - 1:
            raise AsmError('END must be last')
        if w[0] & 0xF:
            raise AsmError(f'instruction {k}: reserved bits')
        code = w[0] >> 24
        half = bool(w[0] >> 4 & 1)
        if half and (code in RAW or name in ('nop', 'end') or name in CONTROL):
            raise AsmError(f'instruction {k}: H flag on {name}')
        if (name in CONTROL or name == 'ldc') and not vsi2:
            raise AsmError(f'instruction {k}: {name} needs vsi2')
        executed += times
        if name in TEXTURE:
            tex_executed += times
        if (name in TEXTURE or name == 'kil' or code in COLOR8) and stage != 'fs':
            raise AsmError(f'instruction {k}: {name} is FS-only')
        if code in COLOR8 and w[0] >> 9 & 1:
            raise AsmError(f'instruction {k}: {name} is already saturated')
        sampler = w[0] >> 5 & 0xF
        if name in TEXTURE:
            if sampler >= SAMPLERS:
                raise AsmError(f'instruction {k}: sampler')
            tex += 1
        elif sampler:
            raise AsmError(f'instruction {k}: sampler field')
        if name not in NO_DST:
            bank, index = w[0] >> 22 & 3, w[0] >> 14 & 0xFF
            ok = (bank == 2 and index < TEMPS) or (bank == 3 and index < outputs)
            if code in RAW:
                ok = (bank == 2 and index < TEMPS) or (name in HALF_OUTPUT and bank == 3 and index < outputs)
            if not ok:
                raise AsmError(f'instruction {k}: destination')
            if bank == 3 and index == 0:
                e = w[0] >> 10 & 0xF
                o0 |= (e >> 3 & 1) | (e >> 1 & 2) | (e << 1 & 4) | (e << 3 & 8)
        else:
            allowed = {'if': 0x00E00000, 'brk': 0x00E00000, 'cont': 0x00E00000, 'loop': 0x00FF8000}.get(name, 0)
            if w[0] & 0x00FFFFE0 & ~allowed:
                raise AsmError(f'instruction {k}: {name} has no destination')
        arity = OPS[name][1]
        if name in ('if', 'brk', 'cont'):
            cond = w[0] >> 21 & 7
            if cond > 4 or (name == 'if' and not cond):
                raise AsmError(f'instruction {k}: condition')
            arity = 2 if cond else 0
        elif name == 'loop':
            arity = w[0] >> 15 & 1
        if name in ('if', 'loop'):
            if len(blocks) == VSI2_MAX_NESTING:
                raise AsmError(f'instruction {k}: nesting too deep')
            if name == 'if':
                blocks.append(['if', False])
            else:
                count_max = w[0] >> 16 & 0xFF
                if not count_max or sum(b[0] == 'loop' for b in blocks) == VSI2_MAX_LOOPS:
                    raise AsmError(f'instruction {k}: loop maximum or loop nesting')
                blocks.append(['loop', times])
                times *= count_max
        elif name == 'else':
            if not blocks or blocks[-1] != ['if', False]:
                raise AsmError(f'instruction {k}: else without if')
            blocks[-1][1] = True
        elif name == 'endif':
            if not blocks or blocks.pop()[0] != 'if':
                raise AsmError(f'instruction {k}: endif without if')
        elif name == 'endloop':
            if not blocks or blocks[-1][0] != 'loop':
                raise AsmError(f'instruction {k}: endloop without loop')
            times = blocks.pop()[1]
        elif name in ('brk', 'cont') and not any(b[0] == 'loop' for b in blocks):
            raise AsmError(f'instruction {k}: {name} outside a loop')
        elif name == 'end' and blocks:
            raise AsmError('END inside a block')
        for i in range(3):
            s = w[1 + i]
            if i >= arity:
                if s:
                    raise AsmError(f'instruction {k}: unused source must be 0')
                continue
            bank, index = s >> 30, s >> 22 & 0xFF
            if name == 'ldc' and i == 0 and bank != 1:
                raise AsmError(f'instruction {k}: ldc reads a constant table')
            if s & 0xFFF or bank == 3 or (bank == 0 and index >= inputs) or (bank == 2 and index >= TEMPS):
                raise AsmError(f'instruction {k}: source {i}')
            if code in COLOR8 and (s >> 12 & 3):
                raise AsmError(f'instruction {k}: {name} has no abs or negate')
    if blocks:
        raise AsmError('unclosed block')
    if vsi2:
        if executed > VSI2_LIMITS[stage][1]:
            raise AsmError(f'{executed} executed instructions; the {stage} limit is {VSI2_LIMITS[stage][1]}')
        if tex_executed > VSI2_MAX_TEX_EXECUTED:
            raise AsmError(f'{tex_executed} executed texture instructions; the limit is {VSI2_MAX_TEX_EXECUTED}')
    if tex > MAX_TEX:
        raise AsmError(f'{tex} texture instructions; the limit is {MAX_TEX}')
    if o0 != 0xF:
        raise AsmError('o0 must be written in full (xyzw)')


def _fmt_src(s):
    bank, index, sw = s >> 30, s >> 22 & 0xFF, s >> 14 & 0xFF
    comps = ''.join(COMP[sw >> (6 - 2 * i) & 3] for i in range(4))
    text = f'{BANK_NAMES[bank]}{index}'
    if comps != 'xyzw':
        text += '.' + (comps[0] if len(set(comps)) == 1 else comps)
    if s >> 12 & 1:
        text = f'|{text}|'
    if s >> 13 & 1:
        text = '-' + text
    return text


def disassemble(stage_word, words):
    check(stage_word, words)
    stage = '.vs' if stage_word & 0xF == 0 else '.fs'
    lines = [stage + (' vsi2' if stage_word >> 8 else '') + (' fp16' if stage_word >> 4 & 0xF else '')]
    for k in range(0, len(words), 4):
        w = words[k:k + 4]
        name = NAMES[w[0] >> 24]
        ops = []
        if name not in NO_DST:
            e = w[0] >> 10 & 0xF
            mask = (e >> 3 & 1) | (e >> 1 & 2) | (e << 1 & 4) | (e << 3 & 8)
            d = f'{BANK_NAMES[w[0] >> 22 & 3]}{w[0] >> 14 & 0xFF}'
            if mask != 0xF:
                d += '.' + ''.join(COMP[i] for i in range(4) if mask >> i & 1)
            ops.append(d)
        arity = OPS[name][1]
        if name in ('if', 'brk', 'cont'):
            cond = w[0] >> 21 & 7
            name += CONDITIONS[cond]
            arity = 2 if cond else 0
        elif name == 'loop':
            ops.append(str(w[0] >> 16 & 0xFF))
            arity = w[0] >> 15 & 1
        ops += [_fmt_src(s) for s in w[1:1 + arity]]
        if name in TEXTURE:
            ops.append(f's{w[0] >> 5 & 0xF}')
        sat = '_sat' if w[0] >> 9 & 1 else ''
        half = '.h' if w[0] >> 4 & 1 else ''
        lines.append(f'{name}{sat}{half} {", ".join(ops)}'.rstrip())
    return '\n'.join(lines) + '\n'


def to_bytes(stage_word, words):
    return struct.pack(f'>{2 + len(words)}I', stage_word, len(words) // 4, *words)


def from_bytes(data):
    stage_word, count = struct.unpack_from('>2I', data)
    if len(data) != 8 + count * 16:
        raise AsmError('binary length does not match the instruction count')
    return stage_word, list(struct.unpack_from(f'>{count * 4}I', data, 8))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('input')
    ap.add_argument('-o', '--output')
    ap.add_argument('-d', '--disassemble', action='store_true')
    ap.add_argument('--format', choices=['bin', 'hex', 'c'], default='bin',
                    help='bin: stage word, count, code; hex: one word per line; c: an initializer')
    args = ap.parse_args(argv)
    try:
        if args.disassemble:
            with open(args.input, 'rb') as f:
                text = disassemble(*from_bytes(f.read()))
            if args.output:
                open(args.output, 'w', encoding='utf-8').write(text)
            else:
                sys.stdout.write(text)
            return 0
        stage_word, words = assemble(open(args.input, encoding='utf-8').read())
    except AsmError as e:
        print(f'{args.input}: {e}', file=sys.stderr)
        return 1
    if args.format == 'bin':
        data = to_bytes(stage_word, words)
        if not args.output:
            print('binary output needs -o', file=sys.stderr)
            return 1
        open(args.output, 'wb').write(data)
        return 0
    all_words = [stage_word, len(words) // 4] + words
    if args.format == 'hex':
        text = ''.join(f'{w:08x}\n' for w in all_words)
    else:
        body = ',\n'.join('    ' + ', '.join(f'0x{w:08X}u' for w in all_words[i:i + 4]) for i in range(0, len(all_words), 4))
        text = f'/* stage word, instruction count, code */\n{{\n{body}\n}}\n'
    if args.output:
        open(args.output, 'w', encoding='utf-8').write(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
