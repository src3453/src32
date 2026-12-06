//! `tokenize`, string literals and numbers of `tools/solc/sol_vm.py`.

use alloc::rc::Rc;
use alloc::string::String;
use alloc::vec::Vec;

use crate::Result;

#[derive(Clone)]
pub struct Loc {
    pub path: Option<Rc<str>>,
    pub line: u32,
    pub column: u32,
}

impl Loc {
    pub fn format(&self) -> String {
        let path = self.path.as_deref().unwrap_or("<source>");
        alloc::format!("{path}:{}:{}", self.line, self.column)
    }
}

#[derive(Clone, Copy, PartialEq)]
pub enum Kind {
    Word,
    /// The text of an `!asm` … `!end` block.
    Asm,
    /// Start and end of the namespace of `!include … as`.
    Enter,
    Leave,
}

#[derive(Clone)]
pub struct Token {
    pub kind: Kind,
    pub text: Rc<str>,
    /// `None` for the markers that replace argument and local names.
    pub loc: Option<Loc>,
    /// The namespace of a top-level token.
    pub ns: Option<Rc<str>>,
}

impl Token {
    /// Whether this is the word `word`.
    pub fn is(&self, word: &str) -> bool {
        self.kind == Kind::Word && &*self.text == word
    }

    /// The word, or "" for any other kind of token.
    pub fn word(&self) -> &str {
        if self.kind == Kind::Word { &self.text } else { "" }
    }
}

/// Python's `str.isspace` for one character.
pub fn is_space(c: char) -> bool {
    c.is_whitespace() || ('\x1c'..='\x1f').contains(&c)
}

pub fn tokenize(source: &str, path: Option<&Rc<str>>) -> Result<Vec<Token>> {
    let mut lexer = Lexer {
        tokens: Vec::new(),
        path: path.cloned(),
        line: 1,
        column: 1,
        token_line: 1,
        token_column: 1,
    };
    // The current token is source[start..i] when `start` is set.
    let mut start: Option<usize> = None;
    let mut in_string = false;
    let mut escaped = false;
    let bytes = source.as_bytes();
    let mut i = 0;
    while i < bytes.len() {
        let ch = source[i..].chars().next().unwrap_or('\0');
        let width = ch.len_utf8();
        if ch == '!' && start.is_none() {
            let line_start = source[..i].rfind('\n').map_or(0, |p| p + 1);
            if source[line_start..i].chars().all(is_space) {
                if let Some(next) = lexer.asm_block(source, i)? {
                    i = next;
                    continue;
                }
            }
        }
        if in_string {
            if escaped {
                escaped = false;
            } else if ch == '\\' {
                escaped = true;
            } else if ch == '"' {
                lexer.push(&source[start.unwrap_or(i)..i + 1]);
                start = None;
                in_string = false;
            } else if ch == '\n' {
                bail!("unterminated string literal");
            }
        } else if ch == '#' {
            if let Some(from) = start.take() {
                lexer.push(&source[from..i]);
            }
            while i < bytes.len() && bytes[i] != b'\n' {
                let c = source[i..].chars().next().unwrap_or('\0');
                lexer.advance(c);
                i += c.len_utf8();
            }
            continue;
        } else if is_space(ch) {
            if let Some(from) = start.take() {
                lexer.push(&source[from..i]);
            }
        } else if matches!(ch, ';' | '(' | ')') {
            if let Some(from) = start.take() {
                lexer.push(&source[from..i]);
            }
            lexer.mark();
            lexer.push(&source[i..i + 1]);
        } else if ch == '"' {
            // `u16"…"` keeps its prefix; any other word ends here.
            if !matches!(start, Some(from) if &source[from..i] == "u16") {
                if let Some(from) = start.take() {
                    lexer.push(&source[from..i]);
                }
                start = Some(i);
            }
            lexer.mark();
            in_string = true;
            escaped = false;
        } else if start.is_none() {
            lexer.mark();
            start = Some(i);
        }
        lexer.advance(ch);
        i += width;
    }
    if in_string {
        bail!("unterminated string literal");
    }
    if let Some(from) = start {
        lexer.push(&source[from..]);
    }
    Ok(lexer.tokens)
}

struct Lexer {
    tokens: Vec<Token>,
    path: Option<Rc<str>>,
    line: u32,
    column: u32,
    token_line: u32,
    token_column: u32,
}

impl Lexer {
    fn advance(&mut self, ch: char) {
        if ch == '\n' {
            self.line += 1;
            self.column = 1;
        } else {
            self.column += 1;
        }
    }

    fn mark(&mut self) {
        self.token_line = self.line;
        self.token_column = self.column;
    }

    fn loc(&self, line: u32, column: u32) -> Loc {
        Loc {
            path: self.path.clone(),
            line,
            column,
        }
    }

    fn push(&mut self, text: &str) {
        let loc = self.loc(self.token_line, self.token_column);
        self.tokens.push(Token {
            kind: Kind::Word,
            text: Rc::from(text),
            loc: Some(loc),
            ns: None,
        });
    }

    /// If the line at `i` is `!asm`, takes the block up to its `!end` line and
    /// returns the position after it.
    fn asm_block(&mut self, source: &str, i: usize) -> Result<Option<usize>> {
        let len = source.len();
        let directive_end = source[i..].find('\n').map_or(len, |p| i + p);
        if source[i..directive_end].trim_matches(is_space) != "!asm" {
            return Ok(None);
        }
        let loc = self.loc(self.line, self.column);
        let missing = || error!("{}: !asm requires terminating !end", loc.format());
        if directive_end == len {
            return Err(missing());
        }
        let block_start = directive_end + 1;
        let mut cursor = block_start;
        loop {
            if cursor > len {
                return Err(missing());
            }
            let (end, after) = match source[cursor..].find('\n') {
                Some(p) => (cursor + p, cursor + p + 1),
                None => (len, len),
            };
            if source[cursor..end].trim_matches(is_space) == "!end" {
                self.tokens.push(Token {
                    kind: Kind::Asm,
                    text: Rc::from(&source[block_start..cursor]),
                    loc: Some(loc.clone()),
                    ns: None,
                });
                for c in source[i..after].chars() {
                    self.advance(c);
                }
                return Ok(Some(after));
            }
            if after == len {
                return Err(missing());
            }
            cursor = after;
        }
    }
}

/// The value of a `"…"` or `u16"…"` token, with Python's escape sequences
/// (`\N{…}` is not supported).
pub fn decode_string(token: &str) -> Result<String> {
    let literal = if token.starts_with("u16\"") { &token[3..] } else { token };
    let invalid = || error!("invalid string literal: {literal}");
    let body = literal
        .strip_prefix('"')
        .and_then(|s| s.strip_suffix('"'))
        .ok_or_else(invalid)?;
    let mut out = String::new();
    let mut chars = body.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '"' {
            return Err(invalid());
        }
        if c != '\\' {
            out.push(c);
            continue;
        }
        let escape = chars.next().ok_or_else(invalid)?;
        let value = match escape {
            '\n' => continue,
            '\\' | '\'' | '"' => escape,
            'a' => '\x07',
            'b' => '\x08',
            'f' => '\x0c',
            'n' => '\n',
            'r' => '\r',
            't' => '\t',
            'v' => '\x0b',
            '0'..='7' => {
                let mut value = escape as u32 - '0' as u32;
                for _ in 0..2 {
                    let Some(digit) = chars.peek().and_then(|d| d.to_digit(8)) else {
                        break;
                    };
                    value = value * 8 + digit;
                    chars.next();
                }
                char::from_u32(value).ok_or_else(invalid)?
            }
            'x' | 'u' | 'U' => {
                let digits = match escape {
                    'x' => 2,
                    'u' => 4,
                    _ => 8,
                };
                let mut value = 0u32;
                for _ in 0..digits {
                    let digit = chars.next().and_then(|d| d.to_digit(16)).ok_or_else(invalid)?;
                    value = value.wrapping_mul(16).wrapping_add(digit);
                }
                // Surrogates cannot be encoded, as in Python.
                char::from_u32(value).ok_or_else(invalid)?
            }
            'N' => return Err(invalid()),
            other => {
                out.push('\\');
                other
            }
        };
        out.push(value);
    }
    Ok(out)
}

fn all_digits(s: &str, radix: u32) -> bool {
    !s.is_empty() && s.chars().all(|c| c.is_digit(radix))
}

/// `-?(digits.digits*(e±digits)?|.digits(e±digits)?|digits e±digits|inf|nan)[fF]`
fn is_float(token: &str) -> bool {
    let Some(body) = token.strip_suffix(['f', 'F']) else {
        return false;
    };
    let body = body.strip_prefix('-').unwrap_or(body);
    if body == "inf" || body == "nan" {
        return true;
    }
    let (mantissa, exponent) = match body.split_once(['e', 'E']) {
        Some((m, e)) => (m, Some(e.strip_prefix(['+', '-']).unwrap_or(e))),
        None => (body, None),
    };
    if exponent.is_some_and(|e| !all_digits(e, 10)) {
        return false;
    }
    match mantissa.split_once('.') {
        Some((whole, fraction)) => {
            (all_digits(whole, 10) && (fraction.is_empty() || all_digits(fraction, 10)))
                || (whole.is_empty() && all_digits(fraction, 10))
        }
        None => exponent.is_some() && all_digits(mantissa, 10),
    }
}

/// `NUMBER_RE`.
pub fn is_number(token: &str) -> bool {
    if is_float(token) {
        return true;
    }
    let core = token.strip_suffix('u').unwrap_or(token);
    if let Some(hex) = core.strip_prefix("0x").or_else(|| core.strip_prefix("0X")) {
        return all_digits(hex, 16);
    }
    if let Some(bin) = core.strip_prefix("0b").or_else(|| core.strip_prefix("0B")) {
        return all_digits(bin, 2);
    }
    all_digits(core.strip_prefix('-').unwrap_or(core), 10)
}

/// Digits in `radix` as a magnitude; `None` above `u32::MAX`.
fn magnitude(digits: &str, radix: u32) -> Option<u32> {
    digits.chars().try_fold(0u32, |value, c| {
        value.checked_mul(radix)?.checked_add(c.to_digit(radix)?)
    })
}

fn split_radix(core: &str) -> (&str, u32) {
    if let Some(hex) = core.strip_prefix("0x").or_else(|| core.strip_prefix("0X")) {
        (hex, 16)
    } else if let Some(bin) = core.strip_prefix("0b").or_else(|| core.strip_prefix("0B")) {
        (bin, 2)
    } else {
        (core, 10)
    }
}

/// `parse_number`: the value of a [`is_number`] token as a 32-bit word.
pub fn parse_number(token: &str) -> Result<i32> {
    if is_float(token) {
        return crate::float::parse_f32(&token[..token.len() - 1])
            .map(|bits| bits as i32)
            .ok_or_else(|| error!("invalid or out-of-range float literal: {token}"));
    }
    let unsigned = token.ends_with('u');
    let core = token.strip_suffix('u').unwrap_or(token);
    let (negative, core) = match core.strip_prefix('-') {
        Some(rest) => (true, rest),
        None => (false, core),
    };
    let (digits, radix) = split_radix(core);
    if !all_digits(digits, radix) {
        bail!("invalid numeric literal: {token}");
    }
    let value = magnitude(digits, radix);
    if radix != 10 {
        return value
            .map(|v| v as i32)
            .ok_or_else(|| error!("hex/binary literal out of range: {token}"));
    }
    if unsigned {
        return match value {
            Some(v) if !negative || v == 0 => Ok(v as i32),
            _ => Err(error!("unsigned literal out of range: {token}")),
        };
    }
    match value {
        Some(v) if !negative && v <= i32::MAX as u32 => Ok(v as i32),
        Some(v) if negative && v <= 1 << 31 => Ok(v.wrapping_neg() as i32),
        _ => Err(error!("signed literal out of range: {token}")),
    }
}

/// The address operand of `!stack_top`, `!var_base` and `!rodata_base`.
pub fn parse_address(directive: &str, token: &str) -> Result<u32> {
    if !is_number(token) || is_float(token) {
        bail!("{directive} requires a numeric address");
    }
    let core = token.trim_end_matches(['u', 'U']);
    let (negative, core) = match core.strip_prefix('-') {
        Some(rest) => (true, rest),
        None => (false, core),
    };
    let (digits, radix) = split_radix(core);
    match magnitude(digits, radix) {
        Some(v) if !negative || v == 0 => Ok(v),
        _ => Err(error!("{directive} address must be in range 0..0xFFFFFFFF")),
    }
}

/// `[A-Za-z_][A-Za-z0-9_]*`
pub fn is_label(name: &str) -> bool {
    let mut chars = name.bytes();
    matches!(chars.next(), Some(c) if c.is_ascii_alphabetic() || c == b'_')
        && chars.all(|c| c.is_ascii_alphanumeric() || c == b'_')
}

/// `label(.label)*`
pub fn is_qualified(name: &str) -> bool {
    name.split('.').all(is_label)
}
