//! `tools/asm/asm.py`: the two-pass assembler with its text preprocessor and
//! far-branch trampolines.

use alloc::borrow::Cow;
use alloc::collections::BTreeMap;
use alloc::rc::Rc;
use alloc::string::{String, ToString};
use alloc::vec::Vec;

use crate::{Files, Result, wax};

/// How the operands of a mnemonic are encoded.
#[derive(Clone, Copy, PartialEq)]
enum Form {
    None,
    R1,
    R,
    Imm,
    Mem,
    Branch,
    Jump,
    Imm32,
    Syscall,
    Mfsr,
    Mtsr,
    ShortR2,
    ShortR3,
    ShortI8,
    ShortU8,
    ShortBranch,
    ShortJump,
    ShortR1,
    ShortNone,
}

impl Form {
    fn size(self) -> i64 {
        use Form::*;
        match self {
            ShortR2 | ShortR3 | ShortI8 | ShortU8 | ShortBranch | ShortJump | ShortR1 | ShortNone => 2,
            _ => 4,
        }
    }
}

fn opcode(mnemonic: &str) -> Option<(u32, Form)> {
    use Form::*;
    Some(match mnemonic {
        "NOP" => (0x00, None),
        "LD" => (0x01, Mem),
        "ST" => (0x02, Mem),
        "ADD" => (0x03, R),
        "ADDI" => (0x04, Imm),
        "SUB" => (0x05, R),
        "SLT" => (0x06, R),
        "BEQ" => (0x07, Branch),
        "BNE" => (0x08, Branch),
        "JMP" => (0x09, Jump),
        "JAL" => (0x0A, Jump),
        "JR" => (0x0B, R1),
        "AND" => (0x0C, R),
        "OR" => (0x0D, R),
        "XOR" => (0x0E, R),
        "SLL" => (0x0F, R),
        "SRL" => (0x10, R),
        "SLA" => (0x11, R),
        "SRA" => (0x12, R),
        "LDB" => (0x13, Mem),
        "LDH" => (0x14, Mem),
        "STB" => (0x15, Mem),
        "STH" => (0x16, Mem),
        "SLTU" => (0x17, R),
        "MUL" => (0x18, R),
        "DIV" => (0x19, R),
        "MOD" => (0x1A, R),
        "MULH" => (0x1B, R),
        "DIVU" => (0x1C, R),
        "JMPS" => (0x1D, Jump),
        "JALS" => (0x1E, Jump),
        "JRS" => (0x1F, R1),
        "IRET" => (0x20, None),
        "JALR" => (0x21, R1),
        "JALRS" => (0x22, R1),
        "SYSCALL" => (0x23, Syscall),
        "MFSR" => (0x24, Mfsr),
        "MTSR" => (0x25, Mtsr),
        "LDIL" => (0x3C, Imm32),
        "LDIH" => (0x3D, Imm32),
        "CPUID" => (0x3E, None),
        "HALT" => (0x3F, None),
        "S.MOV" => (0x0, ShortR2),
        "S.ADD" => (0x1, ShortR3),
        "S.ADDI" => (0x2, ShortI8),
        "S.LD" => (0x3, ShortR2),
        "S.ST" => (0x4, ShortR2),
        "S.BZ" => (0x5, ShortBranch),
        "S.BNZ" => (0x6, ShortBranch),
        "S.JR" => (0x7, ShortR1),
        "S.JAL" => (0x8, ShortJump),
        "S.LDI" => (0x9, ShortU8),
        "S.RET" => (0xF, ShortNone),
        _ => return Option::None,
    })
}

const SYSTEM_REGS: [(&str, i64); 11] = [
    ("STATUS", 0x00), ("EPC", 0x01), ("CAUSE", 0x02), ("USP", 0x08), ("UFP", 0x09), ("UGP", 0x0A),
    ("VCTL", 0x40), ("PTBR", 0x41), ("VFAULT", 0x42), ("TLBFLUSH", 0x43), ("TLBINV", 0x44),
];

struct Line {
    number: u32,
    text: Rc<str>,
}

fn strip_comment(line: &str) -> &str {
    line.split([';', '#']).next().unwrap_or("").trim()
}

fn is_separator(c: char) -> bool {
    c == ',' || c.is_whitespace()
}

/// `\[.*?\]|".*?"|[^,\s]+`: `[…]` and `"…"` stay one token.
fn tokenize(line: &str) -> Vec<&str> {
    let mut tokens = Vec::new();
    let mut rest = line;
    loop {
        rest = rest.trim_start_matches(is_separator);
        let Some(first) = rest.chars().next() else {
            return tokens;
        };
        let close = match first {
            '[' => rest[1..].find(']'),
            '"' => rest[1..].find('"'),
            _ => None,
        };
        let length = match close {
            Some(p) => p + 2,
            None => rest.find(is_separator).unwrap_or(rest.len()),
        };
        tokens.push(&rest[..length]);
        rest = &rest[length..];
    }
}

/// `[+-]?(0x…|0b…|decimal)` with `_` ignored.
fn parse_number(text: &str) -> Option<i64> {
    let text = text.trim();
    let owned: Cow<str> = if text.contains('_') {
        Cow::Owned(text.replace('_', ""))
    } else {
        Cow::Borrowed(text)
    };
    let (sign, body) = match owned.as_bytes().first() {
        Some(b'+') => (1, &owned[1..]),
        Some(b'-') => (-1, &owned[1..]),
        _ => (1, &owned[..]),
    };
    let (digits, radix) = if let Some(hex) = body.strip_prefix("0x") {
        (hex, 16)
    } else if let Some(bin) = body.strip_prefix("0b") {
        (bin, 2)
    } else {
        (body, 10)
    };
    if digits.is_empty() {
        return None;
    }
    let mut value = 0i64;
    for c in digits.chars() {
        // The limit keeps the product in range without `i64::checked_mul`,
        // which the SRC32 backend lacks; no operand is near it.
        if value > 1 << 48 {
            return None;
        }
        value = value * radix + c.to_digit(radix as u32)? as i64;
    }
    Some(sign * value)
}

fn is_name(name: &str) -> bool {
    let mut bytes = name.bytes();
    matches!(bytes.next(), Some(c) if c.is_ascii_alphabetic() || c == b'_')
        && bytes.all(|c| c.is_ascii_alphanumeric() || c == b'_')
}

/// Replaces `name` where it stands as a whole word (`\bname\b`).
fn replace_word(line: &str, name: &str, value: &str) -> String {
    let word = |c: char| c.is_alphanumeric() || c == '_';
    let mut out = String::new();
    let mut copied = 0;
    let mut from = 0;
    while let Some(p) = line[from..].find(name) {
        let start = from + p;
        let end = start + name.len();
        if !line[..start].chars().next_back().is_some_and(word)
            && !line[end..].chars().next().is_some_and(word)
        {
            out += &line[copied..start];
            out += value;
            copied = end;
        }
        from = end;
    }
    out += &line[copied..];
    out
}

#[derive(Default)]
struct Preprocessor {
    macros: BTreeMap<String, (Vec<String>, Vec<String>)>,
    consts: Vec<(String, String)>,
    include_stack: Vec<String>,
    macro_stack: Vec<String>,
    out: Vec<Line>,
}

impl Preprocessor {
    fn source(&mut self, text: &str, directory: &str, files: &dyn Files) -> Result<()> {
        let raw_lines: Vec<&str> = text.lines().collect();
        let mut i = 0;
        while i < raw_lines.len() {
            let number = i as u32 + 1;
            let stripped = strip_comment(raw_lines[i]);
            i += 1;
            if stripped.is_empty() {
                continue;
            }
            let tokens = tokenize(stripped);
            let Some(first) = tokens.first() else {
                continue;
            };
            if first.eq_ignore_ascii_case(".INCLUDE") {
                if tokens.len() != 2 {
                    bail!("line {number}: .INCLUDE expects 1 operand");
                }
                let token = tokens[1];
                let name = token
                    .strip_prefix('"')
                    .and_then(|t| t.strip_suffix('"'))
                    .unwrap_or(token);
                let path = files.resolve(Some(directory), name);
                if self.include_stack.contains(&path) {
                    bail!("line {number}: cyclic .INCLUDE detected for '{path}'");
                }
                let Some(child) = files.read(&path)? else {
                    bail!("line {number}: cannot read '{path}'");
                };
                self.include_stack.push(path.clone());
                self.source(&child, &files.dirname(&path), files)?;
                self.include_stack.pop();
                continue;
            }
            if first.eq_ignore_ascii_case(".DEFINE") {
                let Some(name) = tokens.get(1) else {
                    bail!("line {number}: .DEFINE expects a macro name");
                };
                if !is_name(name) {
                    bail!("line {number}: invalid macro name '{name}'");
                }
                if self.macros.contains_key(*name) {
                    bail!("line {number}: duplicate macro '{name}'");
                }
                let mut parameters: Vec<String> = Vec::new();
                for parameter in &tokens[2..] {
                    if !is_name(parameter) {
                        bail!("line {number}: invalid macro parameter '{parameter}'");
                    }
                    if parameters.iter().any(|p| p == parameter) {
                        bail!("line {number}: duplicate macro parameter '{parameter}'");
                    }
                    parameters.push(parameter.to_string());
                }
                let mut body = Vec::new();
                let mut found_end = false;
                while i < raw_lines.len() {
                    let raw = raw_lines[i];
                    i += 1;
                    let end = tokenize(strip_comment(raw));
                    if end.first().is_some_and(|t| t.eq_ignore_ascii_case(".ENDDEF")) {
                        if end.len() != 1 {
                            bail!("line {i}: .ENDDEF takes no operands");
                        }
                        found_end = true;
                        break;
                    }
                    body.push(raw.to_string());
                }
                if !found_end {
                    bail!("line {number}: missing .ENDDEF for macro '{name}'");
                }
                self.macros.insert(name.to_string(), (parameters, body));
                continue;
            }
            if first.eq_ignore_ascii_case(".CONST") {
                let operands = stripped[first.len()..].trim_start();
                let (name, value) = operands
                    .split_once(char::is_whitespace)
                    .map_or((operands, ""), |(n, v)| (n, v.trim()));
                if !is_name(name) || value.is_empty() {
                    bail!("line {number}: .CONST expects '<name> <replacement>'");
                }
                if self.consts.iter().any(|(n, _)| n == name) {
                    bail!("line {number}: duplicate constant '{name}'");
                }
                self.consts.push((name.to_string(), value.to_string()));
                continue;
            }

            let mut replaced: Cow<str> = Cow::Borrowed(stripped);
            for (name, value) in &self.consts {
                if replaced.contains(name.as_str()) {
                    replaced = Cow::Owned(replace_word(&replaced, name, value));
                }
            }
            let tokens = tokenize(&replaced);
            let Some(&first) = tokens.first() else {
                continue;
            };
            if let Some((parameters, body)) = self.macros.get(first).cloned() {
                if tokens.len() - 1 != parameters.len() {
                    bail!("line {number}: macro '{first}' expects {} operands", parameters.len());
                }
                if self.macro_stack.iter().any(|m| m == first) {
                    bail!("line {number}: recursive macro expansion detected for '{first}'");
                }
                self.macro_stack.push(first.to_string());
                for line in &body {
                    let mut expanded = line.clone();
                    for (parameter, argument) in parameters.iter().zip(&tokens[1..]) {
                        expanded = replace_word(&expanded, parameter, argument);
                    }
                    self.source(&expanded, directory, files)?;
                }
                self.macro_stack.pop();
                continue;
            }
            if first.eq_ignore_ascii_case(".ENDDEF") {
                bail!("line {number}: stray .ENDDEF");
            }
            self.out.push(Line {
                number,
                text: Rc::from(&*replaced),
            });
        }
        Ok(())
    }
}

/// A label-targeted normal-mode branch, for far-jump analysis.
struct BranchRecord {
    index: usize,
    target: String,
    pc: i64,
    conditional: bool,
    link: bool,
}

struct Block {
    address: i64,
    start: usize,
    end: usize,
    perm: u32,
}

pub struct Assembler<'a> {
    files: &'a dyn Files,
    /// Omit padding before the first byte.
    strip: bool,
    /// Keep separate blocks instead of padding the gaps (WAX).
    sparse: bool,
    symbols: BTreeMap<String, i64>,
    lines: Vec<Line>,
    output: Vec<u8>,
    pc: i64,
    image_base: i64,
    blocks: Vec<Block>,
    /// (stack top, stack size) from `.PROTECTED`.
    protection: Option<(u32, u32)>,
    block_base: i64,
    block_start: usize,
    perm: u32,
    block_perm: u32,
    branches: Vec<BranchRecord>,
    far_counter: u32,
}

fn split_label(line: &str) -> Result<(Option<&str>, &str)> {
    let Some((label, rest)) = line.split_once(':') else {
        return Ok((None, line));
    };
    let label = label.trim();
    if !is_name(label) {
        bail!("invalid label '{label}'");
    }
    Ok((Some(label), rest.trim()))
}

fn quoted(item: &str) -> Option<&str> {
    item.strip_prefix('"').map(|t| t.strip_suffix('"').unwrap_or(""))
        .filter(|_| item.ends_with('"'))
}

fn register(token: &str, line: u32) -> Result<u32> {
    let number = match token.as_bytes() {
        [b'R' | b'r', digits @ ..] if !digits.is_empty() => {
            // No leading zeros: `R05` is not a register.
            let plain = digits.iter().all(u8::is_ascii_digit) && (digits.len() == 1 || digits[0] != b'0');
            plain.then(|| token[1..].parse().ok()).flatten()
        }
        _ => None,
    };
    let alias = [("SP", 28), ("FP", 29), ("GP", 30), ("LR", 31)]
        .iter()
        .find(|(name, _)| token.eq_ignore_ascii_case(name))
        .map(|a| a.1);
    match number.or(alias).filter(|&n| n < 32) {
        Some(n) => Ok(n),
        None => Err(error!("line {line}: invalid register '{token}'")),
    }
}

fn short_register(token: &str, line: u32) -> Result<u32> {
    match register(token, line)? {
        r @ 0..=14 => Ok(r),
        31 => Ok(15),
        _ => Err(error!("line {line}: short mode register must be R0..R14 or R31/LR, got '{token}'")),
    }
}

/// `[base]`, `[base+off]`, `[base - off]`.
fn memory(token: &str, line: u32) -> Result<(&str, Cow<'_, str>)> {
    let invalid = || error!("line {line}: invalid memory operand '{token}'");
    let inner = token
        .trim()
        .strip_prefix('[')
        .and_then(|t| t.strip_suffix(']'))
        .ok_or_else(invalid)?
        .trim();
    let end = inner
        .find(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))
        .unwrap_or(inner.len());
    if end == 0 {
        return Err(invalid());
    }
    let (base, rest) = inner.split_at(end);
    let rest = rest.trim_start();
    let offset = match rest.as_bytes().first() {
        Some(b'+') => Cow::Borrowed(rest[1..].trim()),
        Some(b'-') if !rest[1..].trim().is_empty() => Cow::Owned(crate::format!("-{}", rest[1..].trim())),
        _ => Cow::Borrowed("0"),
    };
    let offset = if offset.is_empty() { Cow::Borrowed("0") } else { offset };
    Ok((base, offset))
}

/// The operand of `.ZERO`: a number of zero bytes.
fn zero_count(operands: &[&str], line: u32) -> Result<i64> {
    let [text] = operands else {
        bail!("line {line}: .ZERO expects 1 operand");
    };
    match parse_number(text) {
        Some(count @ 0..=0x100_0000) => Ok(count),
        Some(count) => Err(error!("line {line}: .ZERO count out of range: {count}")),
        None => Err(error!("line {line}: invalid .ZERO count '{text}'")),
    }
}

fn ranged(value: i64, min: i64, max: i64, line: u32, what: &str, kind: &str) -> Result<u32> {
    if value < min || value > max {
        bail!("line {line}: {what} out of {kind} range: {value}");
    }
    Ok(value as u32)
}

fn i16_range(value: i64, line: u32, what: &str) -> Result<u32> {
    Ok(ranged(value, -32768, 32767, line, what, "i16")? & 0xFFFF)
}

impl<'a> Assembler<'a> {
    pub fn new(strip: bool, sparse: bool, files: &'a dyn Files) -> Assembler<'a> {
        Assembler {
            files,
            strip,
            sparse,
            symbols: BTreeMap::new(),
            lines: Vec::new(),
            output: Vec::new(),
            pc: 0,
            image_base: 0,
            blocks: Vec::new(),
            protection: None,
            block_base: 0,
            block_start: 0,
            perm: 0,
            block_perm: 0,
            branches: Vec::new(),
            far_counter: 0,
        }
    }

    /// The value of a label after [`Assembler::assemble`].
    pub fn symbol(&self, name: &str) -> Option<i64> {
        self.symbols.get(name).copied()
    }

    pub fn image_base(&self) -> u32 {
        self.image_base as u32
    }

    pub fn is_protected(&self) -> bool {
        self.protection.is_some()
    }

    /// The assembled bytes (padded, unless sparse).
    pub fn output(&self) -> &[u8] {
        &self.output
    }

    /// The image as a `.wax` entered at `entry` (default: the first byte).
    /// Needs a sparse assembly.
    pub fn wax(&self, entry: Option<&str>) -> Result<Vec<u8>> {
        let base = self.image_base;
        let entry = match entry {
            None => base,
            Some(name) => match self.symbol(name).or_else(|| parse_number(name)) {
                Some(value) => value,
                None => bail!("invalid entry: {name}"),
            },
        };
        let offset = entry - base;
        if !(0..=u32::MAX as i64).contains(&offset) {
            bail!("base and entry_offset must fit u32");
        }
        let blocks = self
            .blocks
            .iter()
            .map(|b| wax::Block {
                address: b.address as u32,
                data: &self.output[b.start..b.end],
                perm: if self.protection.is_some() { b.perm } else { 0 },
            })
            .collect();
        wax::pack(base as u32, offset as u32, blocks, self.protection).map_err(|e| {
            if self.protection.is_some() {
                error!("cannot pack PROTECTED WAX: {e}")
            } else {
                e
            }
        })
    }

    /// Assembles `text`; `.INCLUDE` paths are relative to `directory`.
    pub fn assemble(&mut self, text: &str, _source: &str, directory: &str) -> Result<()> {
        let mut preprocessor = Preprocessor::default();
        preprocessor.source(text, directory, self.files)?;
        self.lines = preprocessor.out;
        // Far branches go through nearby trampolines; each rewrite can push
        // others out of range, so repeat until none is left.
        let limit = 1 + self.lines.len();
        let mut converged = false;
        for _ in 0..limit {
            self.pass1()?;
            let far = self.far_branches();
            if far.is_empty() {
                converged = true;
                break;
            }
            self.insert_trampolines(&far);
        }
        if !converged {
            bail!("far-branch trampoline iteration did not converge");
        }
        self.pass2()?;
        if self.sparse {
            self.close_block();
        }
        Ok(())
    }

    fn pass1(&mut self) -> Result<()> {
        self.pc = 0;
        self.symbols.clear();
        self.branches.clear();
        for (index, entry) in self.lines.iter().enumerate() {
            let number = entry.number;
            let mut line = strip_comment(&entry.text);
            if line.is_empty() {
                continue;
            }
            let (label, rest) = split_label(line)?;
            if let Some(label) = label {
                if self.symbols.insert(label.to_string(), self.pc).is_some() {
                    bail!("line {number}: duplicate label '{label}'");
                }
                line = rest;
            }
            let tokens = tokenize(line);
            let Some(first) = tokens.first() else {
                continue;
            };
            let upper = first.to_ascii_uppercase();
            match upper.as_str() {
                ".ORG" => {
                    if tokens.len() != 2 {
                        bail!("line {number}: .ORG expects 1 operand");
                    }
                    let Some(address) = parse_number(tokens[1]) else {
                        bail!("line {number}: invalid .ORG value '{}'", tokens[1]);
                    };
                    self.pc = address;
                }
                ".PERM" | ".PROTECTED" => {}
                ".BYTE" => self.pc += 1,
                ".WORD" => self.pc += 2,
                ".DWORD" => self.pc += 4,
                ".ZERO" => self.pc += zero_count(&tokens[1..], number)?,
                ".DB" => {
                    for item in &tokens[1..] {
                        self.pc += quoted(item).map_or(1, |t| t.len() as i64);
                    }
                }
                ".STRING" => {
                    let text = line.split_once(".STRING").map_or("", |s| s.1).trim();
                    let Some(text) = quoted(text) else {
                        bail!("line {number}: .STRING expects a quoted string");
                    };
                    self.pc += text.len() as i64;
                }
                mnemonic => {
                    let Some((_, form)) = opcode(mnemonic) else {
                        bail!("line {number}: unknown instruction '{mnemonic}'");
                    };
                    if matches!(form, Form::Branch | Form::Jump) {
                        let at = if form == Form::Branch { 3 } else { 1 };
                        let Some(target) = tokens.get(at) else {
                            bail!("line {number}: {mnemonic} expects {at} operand(s)");
                        };
                        if !target.starts_with("R!") {
                            self.branches.push(BranchRecord {
                                index,
                                target: target.to_string(),
                                pc: self.pc,
                                conditional: form == Form::Branch,
                                link: mnemonic == "JAL",
                            });
                        }
                    }
                    self.pc += form.size();
                }
            }
        }
        Ok(())
    }

    fn far_branches(&self) -> Vec<usize> {
        (0..self.branches.len())
            .filter(|&i| {
                let record = &self.branches[i];
                let address = self.symbol(&record.target).or_else(|| parse_number(&record.target));
                address.is_some_and(|a| !(-32768..=32767).contains(&(a - (record.pc + 4))))
            })
            .collect()
    }

    fn insert_trampolines(&mut self, far: &[usize]) {
        let mut records = far.iter().map(|&i| &self.branches[i]).peekable();
        let mut lines = Vec::with_capacity(self.lines.len() + 8 * far.len());
        for (index, entry) in core::mem::take(&mut self.lines).into_iter().enumerate() {
            let Some(record) = records.next_if(|r| r.index == index) else {
                lines.push(entry);
                continue;
            };
            let number = entry.number;
            self.far_counter += 1;
            let tag = crate::format!("__solc_far_tramp_{}", self.far_counter);
            let end_tag = crate::format!("{tag}_end");
            let mut push = |text: String| {
                lines.push(Line {
                    number,
                    text: Rc::from(text),
                })
            };
            let mut tokens = tokenize(strip_comment(&entry.text));
            if let Some(last) = tokens.last_mut() {
                *last = &tag;
            }
            let indent = &entry.text[..entry.text.len() - entry.text.trim_start().len()];
            push(crate::format!("{indent}{}", tokens.join(" ")));
            if record.conditional {
                push(crate::format!("    JMP {end_tag}"));
            }
            push(crate::format!("{tag}:"));
            if self.symbols.contains_key(&record.target) {
                push(crate::format!("    LDIH R14, {}", record.target));
                push(crate::format!("    LDIL R14, {}", record.target));
            } else {
                let value = parse_number(&record.target).unwrap_or(0) as u32;
                push(crate::format!("    LDIH R14, 0x{:04X}", value >> 16));
                push(crate::format!("    LDIL R14, 0x{:04X}", value & 0xFFFF));
            }
            push(crate::format!("    {} R14", if record.link { "JALR" } else { "JR" }));
            if record.conditional {
                push(crate::format!("{end_tag}:"));
            }
        }
        self.lines = lines;
    }

    fn close_block(&mut self) {
        if self.output.len() > self.block_start {
            self.blocks.push(Block {
                address: self.block_base,
                start: self.block_start,
                end: self.output.len(),
                perm: self.block_perm,
            });
            self.block_start = self.output.len();
        }
    }

    /// Starts the pending block at `address` if it is still empty.
    fn rebase_block(&mut self, address: i64) {
        if self.block_start == self.output.len() {
            if self.blocks.is_empty() {
                self.image_base = address;
            }
            self.block_base = address;
            self.block_perm = self.perm;
        }
    }

    fn set_pc(&mut self, address: i64, line: u32) -> Result<()> {
        if address < 0 {
            bail!("line {line}: negative .ORG value");
        }
        if address < self.pc {
            bail!("line {line}: .ORG overlaps existing output");
        }
        if self.sparse {
            if address > self.pc {
                self.close_block();
            }
            self.rebase_block(address);
        } else if self.strip && self.output.is_empty() {
            self.image_base = address;
        } else {
            let length = address - self.image_base;
            if length > 1 << 24 {
                bail!("line {line}: .ORG leaves too large a gap");
            }
            if length > self.output.len() as i64 {
                self.output.resize(length as usize, 0);
            }
        }
        self.pc = address;
        Ok(())
    }

    /// The address a label or `label+N` / `label-N` operand refers to.
    fn symbol_value(&self, token: &str) -> Option<i64> {
        if let Some(value) = self.symbol(token) {
            return Some(value);
        }
        let at = token.find(['+', '-'])?;
        let (name, offset) = token.split_at(at);
        if offset.len() < 2 || !offset[1..].bytes().all(|b| b.is_ascii_digit()) {
            return None;
        }
        // Not `str::parse`: its overflow check needs an i64 multiplication
        // intrinsic that the SRC32 backend lacks.
        let offset = parse_number(offset)?;
        Some(self.symbol(name)?.wrapping_add(offset) & 0xFFFF_FFFF)
    }

    fn value(&self, token: &str, line: u32) -> Result<i64> {
        self.symbol_value(token)
            .or_else(|| parse_number(token))
            .ok_or_else(|| error!("line {line}: undefined symbol '{token}'"))
    }

    fn emit(&mut self, bytes: &[u8]) {
        self.output.extend_from_slice(bytes);
        self.pc += bytes.len() as i64;
    }

    fn emit32(&mut self, word: u32) {
        self.emit(&word.to_be_bytes());
    }

    fn emit16(&mut self, half: u32) {
        self.emit(&(half as u16).to_be_bytes());
    }

    fn branch_offset(&self, token: &str, line: u32, size: i64) -> Result<i64> {
        if let Some(relative) = token.strip_prefix("R!") {
            return parse_number(relative)
                .ok_or_else(|| error!("line {line}: invalid relative jump target '{token}'"));
        }
        Ok(self.value(token, line)? - (self.pc + size))
    }

    fn system_register(&self, token: &str, line: u32) -> Result<u32> {
        let name = token.trim().to_ascii_uppercase();
        if let Some(&(_, n)) = SYSTEM_REGS.iter().find(|r| r.0 == name) {
            return Ok(n as u32);
        }
        // RGNn_START, RGNn_END, RGNn_FLAGS
        let region = name.strip_prefix("RGN").and_then(|rest| {
            let (n, field) = rest.split_once('_')?;
            let n: u32 = n.parse().ok().filter(|&n| n < 8 && rest.starts_with(char::is_numeric))?;
            let field = ["START", "END", "FLAGS"].iter().position(|f| *f == field)? as u32;
            Some(0x10 + 4 * n + field)
        });
        if let Some(n) = region {
            return Ok(n);
        }
        let Some(value) = parse_number(token) else {
            bail!("line {line}: unknown system register: {token}");
        };
        let region_number = (0x10..0x30).contains(&value) && value % 4 != 3;
        if !region_number && !SYSTEM_REGS.iter().any(|r| r.1 == value) {
            bail!("line {line}: unknown system register number: {token}");
        }
        Ok(value as u32)
    }

    fn pass2(&mut self) -> Result<()> {
        self.pc = 0;
        self.output.clear();
        self.blocks.clear();
        self.protection = None;
        self.block_base = 0;
        self.block_start = 0;
        self.perm = 0;
        self.block_perm = 0;
        self.image_base = 0;
        let lines = core::mem::take(&mut self.lines);
        for entry in &lines {
            let line = strip_comment(&entry.text);
            if line.is_empty() {
                continue;
            }
            let (_, line) = split_label(line)?;
            let tokens = tokenize(line);
            if !tokens.is_empty() {
                self.statement(line, &tokens, entry.number)?;
            }
        }
        self.lines = lines;
        Ok(())
    }

    fn statement(&mut self, line: &str, tokens: &[&str], number: u32) -> Result<()> {
        let upper = tokens[0].to_ascii_uppercase();
        let mnemonic = upper.as_str();
        let operands = &tokens[1..];
        let arity = |count: usize| -> Result<()> {
            if operands.len() != count {
                bail!("line {number}: {mnemonic} expects {count} operand(s)");
            }
            Ok(())
        };
        match mnemonic {
            ".ORG" => {
                arity(1)?;
                let Some(address) = parse_number(operands[0]) else {
                    bail!("line {number}: invalid .ORG value '{}'", operands[0]);
                };
                return self.set_pc(address, number);
            }
            ".PERM" => {
                arity(1)?;
                let mut mask = 0;
                for letter in operands[0].chars() {
                    let bit = match letter.to_ascii_lowercase() {
                        'r' => 1,
                        'w' => 2,
                        'x' => 4,
                        _ => 0,
                    };
                    if bit == 0 || mask & bit != 0 {
                        bail!("line {number}: .PERM expects letters from 'rwx'");
                    }
                    mask |= bit;
                }
                self.perm = mask;
                if self.sparse {
                    self.close_block();
                    self.rebase_block(self.pc);
                }
                return Ok(());
            }
            ".PROTECTED" => {
                if operands.len() != 2 {
                    bail!("line {number}: .PROTECTED expects a stack top and a stack size");
                }
                if self.protection.is_some() {
                    bail!("line {number}: .PROTECTED may only appear once");
                }
                let u32_value = |token: &str, what: &str| -> Result<u32> {
                    let value = self.value(token, number)?;
                    ranged(value, -0x8000_0000, 0xFFFF_FFFF, number, what, "signed/u32")
                };
                let top = u32_value(operands[0], "stack top")?;
                let size = u32_value(operands[1], "stack size")?;
                self.protection = Some((top, size));
                return Ok(());
            }
            ".BYTE" | ".WORD" | ".DWORD" => {
                arity_at_least(operands, number, mnemonic)?;
                let value = self.value(operands[0], number)?;
                match mnemonic {
                    ".BYTE" => self.emit(&[value as u8]),
                    ".WORD" => self.emit16(value as u32),
                    _ => self.emit32(value as u32),
                }
                return Ok(());
            }
            ".ZERO" => {
                let count = zero_count(operands, number)?;
                self.output.resize(self.output.len() + count as usize, 0);
                self.pc += count;
                return Ok(());
            }
            ".DB" => {
                for item in operands {
                    match quoted(item) {
                        Some(text) => self.emit(text.as_bytes()),
                        None => {
                            let value = self.value(item, number)?;
                            self.emit(&[value as u8]);
                        }
                    }
                }
                return Ok(());
            }
            ".STRING" => {
                let text = line.split_once(".STRING").map_or("", |s| s.1).trim();
                let text = quoted(text).unwrap_or("");
                self.emit(text.as_bytes());
                return Ok(());
            }
            _ => {}
        }
        let Some((code, form)) = opcode(mnemonic) else {
            bail!("line {number}: unknown instruction '{mnemonic}'");
        };
        let high = code << 26;
        match form {
            Form::None => self.emit32(high),
            Form::R1 => {
                arity(1)?;
                self.emit32(high | register(operands[0], number)? << 21);
            }
            Form::Syscall => {
                if !matches!(operands.len(), 1 | 2) {
                    bail!("line {number}: SYSCALL expects 1 or 2 operands");
                }
                let byte = |token: &str, what: &str| -> Result<u32> {
                    ranged(self.value(token, number)?, 0, 0xFF, number, what, "u8")
                };
                let call = byte(operands[0], "syscall number")?;
                let context = match operands.get(1) {
                    Some(t) => byte(t, "syscall context")?,
                    None => 0,
                };
                self.emit32(high | context << 8 | call);
            }
            Form::Mfsr => {
                arity(2)?;
                let rd = register(operands[0], number)?;
                let sr = self.system_register(operands[1], number)?;
                self.emit32(high | rd << 21 | sr);
            }
            Form::Mtsr => {
                arity(2)?;
                let sr = self.system_register(operands[0], number)?;
                let rs = register(operands[1], number)?;
                self.emit32(high | rs << 16 | sr);
            }
            Form::R => {
                arity(3)?;
                let rd = register(operands[0], number)?;
                let rs1 = register(operands[1], number)?;
                let rs2 = register(operands[2], number)?;
                self.emit32(high | rd << 21 | rs1 << 16 | rs2 << 11);
            }
            Form::Imm32 => {
                arity(2)?;
                let rd = register(operands[0], number)?;
                let mut value = self.value(operands[1], number)?;
                if self.symbol_value(operands[1]).is_some() {
                    value = if mnemonic == "LDIH" { value >> 16 } else { value } & 0xFFFF;
                }
                if !(-0x8000..=0xFFFF).contains(&value) {
                    bail!("line {number}: immediate out of 16-bit range: {value}");
                }
                self.emit32(high | rd << 21 | (value as u32 & 0xFFFF));
            }
            Form::Imm => {
                arity(3)?;
                let rd = register(operands[0], number)?;
                let rs1 = register(operands[1], number)?;
                let value = i16_range(self.value(operands[2], number)?, number, "immediate")?;
                self.emit32(high | rd << 21 | rs1 << 16 | value);
            }
            Form::Mem => {
                arity(2)?;
                let store_first = mnemonic.starts_with("ST") && operands[0].starts_with('[');
                let (register_token, memory_token) = if store_first {
                    (operands[1], operands[0])
                } else {
                    (operands[0], operands[1])
                };
                let rd = register(register_token, number)?;
                let (base, offset) = memory(memory_token, number)?;
                let base = register(base, number)?;
                let offset = i16_range(self.value(&offset, number)?, number, "offset")?;
                self.emit32(high | rd << 21 | base << 16 | offset);
            }
            Form::Branch => {
                arity(3)?;
                let rs1 = register(operands[0], number)?;
                let rs2 = register(operands[1], number)?;
                let offset = self.branch_offset(operands[2], number, 4)?;
                let offset = i16_range(offset, number, "branch offset")?;
                // The rd field holds rs2.
                self.emit32(high | rs2 << 21 | rs1 << 16 | offset);
            }
            Form::Jump => {
                arity(1)?;
                let offset = self.branch_offset(operands[0], number, 4)?;
                self.emit32(high | i16_range(offset, number, "jump offset")?);
            }
            Form::ShortR2 => {
                arity(2)?;
                let rd = short_register(operands[0], number)?;
                let rs1 = short_register(operands[1], number)?;
                self.emit16(code << 12 | rd << 8 | rs1 << 4);
            }
            Form::ShortR3 => {
                arity(3)?;
                let rd = short_register(operands[0], number)?;
                let rs1 = short_register(operands[1], number)?;
                let rs2 = short_register(operands[2], number)?;
                self.emit16(code << 12 | rd << 8 | rs1 << 4 | rs2);
            }
            Form::ShortR1 => {
                arity(1)?;
                self.emit16(code << 12 | short_register(operands[0], number)? << 8);
            }
            Form::ShortI8 | Form::ShortU8 | Form::ShortBranch => {
                arity(2)?;
                let rd = short_register(operands[0], number)?;
                let value = match form {
                    Form::ShortI8 => {
                        ranged(self.value(operands[1], number)?, -128, 127, number, "immediate", "i8")?
                    }
                    Form::ShortU8 => {
                        ranged(self.value(operands[1], number)?, 0, 0xFF, number, "immediate", "u8")?
                    }
                    _ => {
                        let offset = self.branch_offset(operands[1], number, 2)?;
                        ranged(offset, -128, 127, number, "branch offset", "i8")?
                    }
                };
                self.emit16(code << 12 | rd << 8 | (value & 0xFF));
            }
            Form::ShortJump => {
                arity(1)?;
                let offset = self.branch_offset(operands[0], number, 2)?;
                let offset = ranged(offset, -2048, 2047, number, "jump offset", "i12")?;
                self.emit16(code << 12 | (offset & 0x0FFF));
            }
            Form::ShortNone => {
                arity(0)?;
                self.emit16(code << 12);
            }
        }
        Ok(())
    }
}

fn arity_at_least(operands: &[&str], line: u32, mnemonic: &str) -> Result<()> {
    if operands.is_empty() {
        bail!("line {line}: {mnemonic} expects 1 operand(s)");
    }
    Ok(())
}
