//! VSI assembler and disassembler (doc/spec_VPU.md §11.2–11.3, §11.12–11.14).
//! The syntax and the encoding are those of `tools/vpu/vpuasm.py`, which is the
//! reference; `vpu_studio` uses this copy so that every keystroke can be
//! assembled in-process. The static check is `shader::decode`.

use super::shader::{self, Bank, Cond, Op, Program};

/// Mnemonic and opcode. `if`, `brk` and `cont` take a condition suffix.
const OPS: &[(&str, Op)] = &[
    ("nop", Op::Nop),
    ("mov", Op::Mov),
    ("add", Op::Add),
    ("mul", Op::Mul),
    ("mad", Op::Mad),
    ("dp3", Op::Dp3),
    ("dp4", Op::Dp4),
    ("min", Op::Min),
    ("max", Op::Max),
    ("slt", Op::Slt),
    ("sge", Op::Sge),
    ("cmp", Op::Cmp),
    ("frc", Op::Frc),
    ("flr", Op::Flr),
    ("rcp", Op::Rcp),
    ("rsq", Op::Rsq),
    ("ex2", Op::Ex2),
    ("lg2", Op::Lg2),
    ("ldc", Op::Ldc),
    ("tex", Op::Tex),
    ("kil", Op::Kil),
    ("txb", Op::Txb),
    ("txl", Op::Txl),
    ("if", Op::If),
    ("else", Op::Else),
    ("endif", Op::Endif),
    ("loop", Op::Loop),
    ("endloop", Op::Endloop),
    ("brk", Op::Brk),
    ("cont", Op::Cont),
    ("pmov", Op::Pmov),
    ("padd", Op::Padd),
    ("pmul", Op::Pmul),
    ("pmad", Op::Pmad),
    ("pmin", Op::Pmin),
    ("pmax", Op::Pmax),
    ("pcmp", Op::Pcmp),
    ("pslt", Op::Pslt),
    ("pkh", Op::Pkh),
    ("uph0", Op::Uph0),
    ("uph1", Op::Uph1),
    ("pk8", Op::Pk8),
    ("up8", Op::Up8),
    ("mul8", Op::Mul8),
    ("add8", Op::Add8),
    ("sub8", Op::Sub8),
    ("min8", Op::Min8),
    ("max8", Op::Max8),
    ("lrp8", Op::Lrp8),
    ("mad8", Op::Mad8),
    ("spa8", Op::Spa8),
    ("tex8", Op::Tex8),
    ("end", Op::End),
];
const CONDITIONS: [(&str, Cond); 4] = [("lt", Cond::Lt), ("ge", Cond::Ge), ("eq", Cond::Eq), ("ne", Cond::Ne)];
const COMPONENTS: &str = "xyzw";

/// Whether `word` is an instruction mnemonic, with its condition, `_sat` and `.h`.
pub fn is_mnemonic(word: &str) -> bool {
    let word = word.strip_suffix(".h").unwrap_or(word);
    parse_mnemonic(word.strip_suffix("_sat").unwrap_or(word)).is_some()
}

fn parse_mnemonic(name: &str) -> Option<(Op, Cond)> {
    for base in ["if", "brk", "cont"] {
        if let Some(suffix) = name.strip_prefix(base) {
            if let Some((_, cond)) = CONDITIONS.iter().find(|(c, _)| *c == suffix) {
                return parse_mnemonic(base).map(|(op, _)| (op, *cond));
            }
        }
    }
    OPS.iter().find(|(n, _)| *n == name).map(|&(_, op)| (op, Cond::Always))
}

/// An error in the source; `line` counts from 1, 0 when it is about the whole program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AsmError {
    pub line: usize,
    pub message: String,
}

#[derive(Clone, Debug)]
pub struct Assembled {
    /// The `stage` word of `SHADER_UPLOAD`.
    pub stage_word: u32,
    pub words: Vec<u32>,
    /// Source line of every instruction.
    pub lines: Vec<usize>,
    pub program: Program,
}

type Res<T> = Result<T, String>;

fn register(text: &str) -> Res<(Bank, u8)> {
    let bad = || format!("bad register '{text}'");
    let mut chars = text.chars();
    let bank = match chars.next() {
        Some('v') => Bank::Input,
        Some('c') => Bank::Const,
        Some('r') => Bank::Temp,
        Some('o') => Bank::Output,
        _ => return Err(bad()),
    };
    let digits = chars.as_str();
    if digits.is_empty() || !digits.bytes().all(|b| b.is_ascii_digit()) {
        return Err(bad());
    }
    Ok((bank, digits.parse().map_err(|_| bad())?))
}

fn component(c: char) -> Res<u8> {
    COMPONENTS.find(c).map(|i| i as u8).ok_or_else(|| format!("bad component '{c}'"))
}

/// A destination: bank, index, write mask (x = bit 0).
fn destination(text: &str) -> Res<(Bank, u8, u8)> {
    let (reg, comps) = text.split_once('.').map_or((text, None), |(r, c)| (r, Some(c)));
    let (bank, index) = register(reg)?;
    let mut mask = 0xf;
    if let Some(comps) = comps {
        mask = 0;
        for c in comps.chars() {
            let bit = 1 << component(c)?;
            if mask >= bit {
                return Err("the write mask must be in xyzw order".into());
            }
            mask |= bit;
        }
        if mask == 0 {
            return Err(format!("bad destination '{text}'"));
        }
    }
    Ok((bank, index, mask))
}

fn source(text: &str) -> Res<u32> {
    let (body, negate) = text.strip_prefix('-').map_or((text, false), |t| (t, true));
    let inner = body.strip_prefix('|').and_then(|t| t.strip_suffix('|'));
    let body_text = inner.unwrap_or(body);
    let (reg, comps) = body_text.split_once('.').map_or((body_text, "xyzw"), |(r, c)| (r, c));
    let (bank, index) = register(reg)?;
    let lanes = comps.chars().map(component).collect::<Res<Vec<u8>>>()?;
    let swizzle = match lanes[..] {
        [a] => [a; 4],
        [a, b, c, d] => [a, b, c, d],
        _ => return Err("a swizzle needs 1 or 4 components".into()),
    };
    Ok(shader::src_swizzle(bank, index, swizzle) | u32::from(negate) << 13 | u32::from(inner.is_some()) << 12)
}

fn instruction(text: &str) -> Res<[u32; 4]> {
    let split = text.find(char::is_whitespace).unwrap_or(text.len());
    let (word, rest) = (&text[..split], text[split..].trim());
    let (name, half) = word.strip_suffix(".h").map_or((word, false), |n| (n, true));
    let (name, saturate) = name.strip_suffix("_sat").map_or((name, false), |n| (n, true));
    let (op, cond) = parse_mnemonic(name).ok_or_else(|| format!("unknown instruction '{name}'"))?;
    if half && op.uses_raw_bits() {
        return Err(format!(".h is not allowed on {name}"));
    }
    let mut operands: Vec<&str> = if rest.is_empty() { vec![] } else { rest.split(',').map(str::trim).collect() };
    let sources = |operands: &[&str]| operands.iter().map(|o| source(o)).collect::<Res<Vec<u32>>>();
    let expect = |found: usize, wanted: usize| {
        if found == wanted { Ok(()) } else { Err(format!("{name} takes {wanted} source(s), found {found}")) }
    };
    if op.is_control() {
        if saturate || half {
            return Err(format!("{name} takes no modifiers"));
        }
        if op == Op::Loop {
            let max = operands.first().and_then(|o| o.parse::<u8>().ok()).filter(|&n| n > 0 && operands.len() <= 2);
            let max = max.ok_or("loop takes a maximum of 1 to 255 and an optional count")?;
            return Ok(shader::encode_control(op, cond, max, &sources(&operands[1..])?));
        }
        if op == Op::If && cond == Cond::Always {
            return Err("if needs a condition (iflt, ifge, ifeq, ifne)".into());
        }
        expect(operands.len(), if cond == Cond::Always { 0 } else { 2 })?;
        return Ok(shader::encode_control(op, cond, 0, &sources(&operands)?));
    }
    let mut sampler = 0;
    if op.is_texture() {
        let unit = operands.last().and_then(|o| o.strip_prefix('s')).and_then(|n| n.parse::<u8>().ok());
        sampler = unit.filter(|&n| n < 16).ok_or_else(|| format!("{name} needs a sampler sN last"))?;
        operands.pop();
    }
    let mut dst = (Bank::Input, 0, 0);
    if op.has_dst() {
        if operands.is_empty() {
            return Err("missing destination".into());
        }
        dst = destination(operands.remove(0))?;
    } else if saturate {
        return Err(format!("{name} has no destination to saturate"));
    }
    if saturate && op.is_color8() {
        return Err(format!("{name} is already saturated"));
    }
    expect(operands.len(), op.sources())?;
    Ok(shader::encode_h(op, dst, saturate, sampler, half, &sources(&operands)?))
}

/// Assembles and checks one program.
pub fn assemble(text: &str) -> Result<Assembled, AsmError> {
    let mut stage_word = None;
    let (mut words, mut lines) = (Vec::new(), Vec::new());
    for (n, raw) in text.lines().enumerate() {
        let error = |message: String| AsmError { line: n + 1, message };
        let code = raw.split([';', '#']).next().unwrap_or("").trim();
        if code.is_empty() {
            continue;
        }
        if code.starts_with('.') {
            let mut parts = code.split_whitespace();
            let stage = match (parts.next(), stage_word) {
                (Some(".vs"), None) => 0,
                (Some(".fs"), None) => 1,
                _ => return Err(error("expected one .vs or .fs directive".into())),
            };
            let mut word = stage;
            for option in parts {
                let bit = match option {
                    "fp16" => 1 << 4,
                    "vsi2" => 1 << 8,
                    _ => 0,
                };
                if bit == 0 || word & bit != 0 {
                    return Err(error(format!("unknown option '{option}'")));
                }
                word |= bit;
            }
            stage_word = Some(word);
            continue;
        }
        if stage_word.is_none() {
            return Err(error("missing .vs or .fs".into()));
        }
        words.extend(instruction(code).map_err(error)?);
        lines.push(n + 1);
    }
    let Some(stage_word) = stage_word else {
        return Err(AsmError { line: 0, message: "empty program".into() });
    };
    let mut at = None;
    match shader::decode_at(stage_word, &words, &mut at) {
        Ok(program) => Ok(Assembled { stage_word, words, lines, program }),
        Err(message) => Err(AsmError { line: at.map_or(0, |i| lines[i]), message: message.into() }),
    }
}

fn format_source(s: &shader::Src) -> String {
    let mut text = format!("{}{}", bank_letter(s.bank), s.index);
    if s.swizzle != [0, 1, 2, 3] {
        let comps: String = s.swizzle.iter().map(|&i| COMPONENTS.as_bytes()[i as usize] as char).collect();
        text.push('.');
        text.push_str(if s.swizzle.iter().all(|&c| c == s.swizzle[0]) { &comps[..1] } else { &comps });
    }
    if s.abs {
        text = format!("|{text}|");
    }
    if s.negate {
        text.insert(0, '-');
    }
    text
}

fn bank_letter(bank: Bank) -> char {
    match bank {
        Bank::Input => 'v',
        Bank::Const => 'c',
        Bank::Temp => 'r',
        Bank::Output => 'o',
    }
}

/// How many of `src` an instruction uses.
pub fn source_count(i: &shader::Instr) -> usize {
    match i.op {
        Op::Brk | Op::Cont if i.cond == Cond::Always => 0,
        Op::Loop => usize::from(i.count_src),
        op => op.sources(),
    }
}

pub fn format_instruction(i: &shader::Instr) -> String {
    let mut name = OPS.iter().find(|(_, op)| *op == i.op).map_or("?", |(n, _)| n).to_string();
    if let Some((suffix, _)) = CONDITIONS.iter().find(|(_, c)| *c == i.cond) {
        name.push_str(suffix);
    }
    if i.saturate {
        name.push_str("_sat");
    }
    if i.half {
        name.push_str(".h");
    }
    let mut operands = Vec::new();
    if i.op.has_dst() {
        let mut d = format!("{}{}", bank_letter(i.dst_bank), i.dst_index);
        if i.mask != 0xf {
            d.push('.');
            d.extend(COMPONENTS.chars().enumerate().filter(|(c, _)| i.mask >> c & 1 != 0).map(|(_, c)| c));
        }
        operands.push(d);
    }
    if i.op == Op::Loop {
        operands.push(i.max.to_string());
    }
    operands.extend(i.src[..source_count(i)].iter().map(format_source));
    if i.op.is_texture() {
        operands.push(format!("s{}", i.sampler));
    }
    format!("{name} {}", operands.join(", ")).trim_end().to_string()
}

/// The `.vs` / `.fs` line of a program.
pub fn directive(p: &Program) -> String {
    let stage = if p.stage == shader::Stage::Vertex { ".vs" } else { ".fs" };
    let isa = if p.isa >= 2 { " vsi2" } else { "" };
    let precision = if p.precision == shader::Precision::Fp16 { " fp16" } else { "" };
    format!("{stage}{isa}{precision}")
}

pub fn disassemble(p: &Program) -> String {
    let mut out = directive(p);
    out.push('\n');
    for i in &p.code {
        out.push_str(&format_instruction(i));
        out.push('\n');
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixture(name: &str) -> String {
        std::fs::read_to_string(format!("{}/tools/vpu/fixtures/{name}", env!("CARGO_MANIFEST_DIR"))).unwrap()
    }

    /// The fixtures `vpuasm.py` is tested with: stage word, count, code.
    #[test]
    fn encodes_the_fixtures_of_the_python_assembler() {
        for name in ["sample", "loop"] {
            let a = assemble(&fixture(&format!("{name}.fsh"))).unwrap();
            let mut words = vec![a.stage_word, a.words.len() as u32 / 4];
            words.extend(&a.words);
            let expected: Vec<u32> =
                fixture(&format!("{name}.hex")).split_whitespace().map(|w| u32::from_str_radix(w, 16).unwrap()).collect();
            assert_eq!(words, expected, "{name}");
        }
    }

    #[test]
    fn every_mnemonic_round_trips() {
        for &(name, op) in OPS {
            let line = if op.is_control() {
                match op {
                    Op::Loop => "loop 3, c1.x\nendloop".into(),
                    Op::If | Op::Else | Op::Endif => "iflt r0.x, -|c1.y|\nelse\nendif".into(),
                    Op::Endloop => "loop 3\nendloop".into(),
                    _ => format!("loop 3\n{name}\n{name}ne v1, r2\nendloop"),
                }
            } else {
                let mut operands = vec![];
                if op.has_dst() {
                    operands.push("r1.xz");
                }
                operands.extend(["c3", "r2.x", "r4.wzyx"].iter().take(op.sources()));
                if op.is_texture() {
                    operands.push("s2");
                }
                format!("{name} {}", operands.join(", ")).trim_end().to_string()
            };
            // END must be last, so it closes the program by itself.
            let text = if op == Op::End {
                ".fs vsi2\nmov o0, c0\nend\n".to_string()
            } else {
                format!(".fs vsi2\n{line}\nmov o0, c0\n")
            };
            let a = assemble(&text).unwrap_or_else(|e| panic!("{text}: {e:?}"));
            assert_eq!(disassemble(&a.program), text);
        }
    }

    #[test]
    fn errors_name_the_source_line() {
        let line = |text: &str| assemble(text).unwrap_err().line;
        assert_eq!(line(".vs\n\nfoo r0, r1\n"), 3);
        assert_eq!(line(".vs\nmov o0, v0\ntex r0, v0, s0\n"), 3); // FS only, found by the static check
        assert_eq!(line(".fs\nmov o0, v12\n"), 2);
        assert_eq!(line(".fs\nmov o0.zx, v1\n"), 2);
        assert_eq!(line(".fs\nloop 4\nendloop\nmov o0, v1"), 2); // needs vsi2
        assert_eq!(line(".fs\nmov o0.xyz, v1\n"), 0); // o0 not fully written
        assert_eq!(line(""), 0);
        assert_eq!(line("mov o0, v1"), 1);
        for text in ["mov o0, v1.xy", "mov o0", "mov o0, v1, v2", "tex o0, v1", "mov o0, v300", "mov o0, v+1", "if", "mov_sat.q o0, v1"] {
            assert_eq!(line(&format!(".fs vsi2\n{text}\n")), 2, "{text}");
        }
    }
}
