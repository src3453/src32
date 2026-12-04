//! `compile_program` of `tools/solc/sol_vm.py`: source to stack instructions.

use alloc::collections::{BTreeMap, BTreeSet};
use alloc::rc::Rc;
use alloc::string::{String, ToString};
use alloc::vec::Vec;

use crate::lexer::{
    Kind, Loc, Token, decode_string, is_label, is_number, is_qualified, parse_address,
    parse_number, tokenize,
};
use crate::{Files, Options, Result};

const STRING_POOL_BASE: u32 = 0x0002_0000;
pub const STACK_SIZE_BYTES: u32 = 0x0010_0000;
const FOUNDATION_STACK_TOP: u32 = 0x00C0_0000;
const FOUNDATION_STACK_SIZE_BYTES: u32 = 0x0004_0000;

#[derive(Clone, Copy, PartialEq)]
pub enum Op {
    Add, Sub, Mul, Div, Mod, Neg, And, Or, Xor, Not, Shl, Shr,
    Dup, Drop, Swap, Over, Rot, Nip, Tuck,
    Ld, St, Ldb, Ldh, Stb, Sth,
    Eq, Neq, Lt, Gt, Le, Ge, Sgn,
    Ret, Retn, StackSize, Halt,
    Push, Arg, ArgAddr, LocalAddr, Call, Asm, Jmp, Jz, Jnz,
}

/// The words that are an instruction by themselves.
const SIMPLE_OPS: [Op; 36] = [
    Op::Add, Op::Sub, Op::Mul, Op::Div, Op::Mod, Op::Neg, Op::And, Op::Or, Op::Xor, Op::Not,
    Op::Shl, Op::Shr, Op::Dup, Op::Drop, Op::Swap, Op::Over, Op::Rot, Op::Nip, Op::Tuck, Op::Ld,
    Op::St, Op::Ldb, Op::Ldh, Op::Stb, Op::Sth, Op::Eq, Op::Neq, Op::Lt, Op::Gt, Op::Le, Op::Ge,
    Op::Sgn, Op::Ret, Op::Retn, Op::StackSize, Op::Halt,
];

impl Op {
    pub fn name(self) -> &'static str {
        const NAMES: [&str; 45] = [
            "add", "sub", "mul", "div", "mod", "neg", "and", "or", "xor", "not", "shl", "shr",
            "dup", "drop", "swap", "over", "rot", "nip", "tuck", "ld", "st", "ldb", "ldh", "stb",
            "sth", "eq", "neq", "lt", "gt", "le", "ge", "sgn", "ret", "retn", "stacksize", "halt",
            "push", "arg", "arg_addr", "local_addr", "call", "asm", "jmp", "jz", "jnz",
        ];
        NAMES[self as usize]
    }
}

#[derive(Clone)]
pub enum Arg {
    None,
    Int(i64),
    /// A label, function or `!asm` text.
    Text(Rc<str>),
}

#[derive(Clone)]
pub struct Instruction {
    pub op: Op,
    pub arg: Arg,
    pub loc: Option<Loc>,
}

impl Instruction {
    pub fn int(&self) -> i64 {
        match self.arg {
            Arg::Int(v) => v,
            _ => 0,
        }
    }

    pub fn text(&self) -> &str {
        match &self.arg {
            Arg::Text(s) => s,
            _ => "",
        }
    }
}

#[derive(Clone, Copy)]
pub struct FunctionMeta {
    pub argcount: u32,
    pub n_locals: u32,
}

pub struct Program {
    pub instructions: Vec<Instruction>,
    pub labels: BTreeMap<String, usize>,
    pub functions: BTreeMap<String, FunctionMeta>,
    pub read_only_data: Vec<(u32, Vec<u8>)>,
    pub irq_handlers: BTreeMap<u32, String>,
    pub stack_size: u32,
    pub required_stack_size: Option<u32>,
    pub stack_top: u32,
    pub var_base: u32,
    pub rodata_base: u32,
    /// End (exclusive) of the global variables allocated from `var_base`.
    pub var_end: u32,
    pub foundation: bool,
    /// Whether a directive or an option set the address.
    pub explicit_var_base: bool,
    pub explicit_rodata_base: bool,
}

type Symbols<T> = BTreeMap<(Option<Rc<str>>, String), T>;

struct Function {
    internal: Rc<str>,
    source_name: Rc<str>,
    args: Vec<Rc<str>>,
    body: Vec<Token>,
    locals: Vec<(Rc<str>, Option<i32>)>,
    namespace: Option<Rc<str>>,
    loc: Option<Loc>,
}

/// The function a word stream belongs to.
struct Scope<'a> {
    func: &'a str,
    locals: &'a [(Rc<str>, Option<i32>)],
    args: &'a [Rc<str>],
}

#[derive(Default)]
struct Front {
    instructions: Vec<Instruction>,
    labels: BTreeMap<String, usize>,
    read_only_data: Vec<(u32, Vec<u8>)>,
    constants: Symbols<i32>,
    variables: Symbols<u32>,
    macros: BTreeMap<Rc<str>, Token>,
    function_symbols: Symbols<Rc<str>>,
    /// (utf-16, text) -> address.
    strings: BTreeMap<(bool, String), u32>,
    label_counter: u32,
    next_var: u32,
    next_string: u32,
    stack_top: u32,
    var_base: u32,
    rodata_base: u32,
    stack_top_given: bool,
    var_base_given: bool,
    rodata_base_given: bool,
    seen_stack_top: bool,
    seen_var_base: bool,
    seen_rodata_base: bool,
    stack_size: u32,
    required_stack_size: Option<u32>,
    forced_stack_size: bool,
}

/// Looks `name` up in one namespace if qualified, else from `namespace`
/// outwards to the global scope.
fn resolve<'a, T>(table: &'a Symbols<T>, name: &str, namespace: Option<&str>) -> Option<&'a T> {
    if let Some((qualifier, member)) = name.rsplit_once('.') {
        if !is_qualified(qualifier) || !is_label(member) {
            return None;
        }
        return table.get(&(Some(Rc::from(qualifier)), member.to_string()));
    }
    let mut candidate = namespace;
    let name = name.to_string();
    loop {
        if let Some(found) = table.get(&(candidate.map(Rc::from), name.clone())) {
            return Some(found);
        }
        let current = candidate?;
        candidate = current.rsplit_once('.').map(|(outer, _)| outer);
    }
}

fn internal_name(namespace: Option<&str>, name: &str) -> String {
    let Some(namespace) = namespace else {
        return name.to_string();
    };
    let mut out = String::from("__solc_ns_");
    for part in namespace.split('.') {
        out += &alloc::format!("{}_{part}_", part.len());
    }
    out += &alloc::format!("{}_{name}", name.len());
    out
}

fn expand_includes(
    tokens: Vec<Token>,
    base: Option<&str>,
    seen: &mut BTreeSet<String>,
    files: &dyn Files,
    out: &mut Vec<Token>,
) -> Result<()> {
    let mut i = 0;
    while i < tokens.len() {
        if !tokens[i].is("!include") {
            out.push(tokens[i].clone());
            i += 1;
            continue;
        }
        let Some(name_token) = tokens.get(i + 1) else {
            bail!("!include requires a filename");
        };
        let raw = name_token.word();
        let name = if raw.starts_with('"') && raw.ends_with('"') {
            decode_string(raw)?
        } else {
            raw.to_string()
        };
        let mut alias = None;
        let mut consumed = 2;
        if tokens.get(i + 2).is_some_and(|t| t.is("as")) {
            let Some(token) = tokens.get(i + 3) else {
                bail!("!include as requires a namespace");
            };
            if !is_label(token.word()) {
                bail!("invalid include namespace: {}", token.word());
            }
            alias = Some(token.text.clone());
            consumed = 4;
        }
        let path = files.resolve(base, &name);
        if seen.contains(&path) {
            bail!("circular include detected: {path}");
        }
        let Some(text) = files.read(&path)? else {
            bail!("include file not found: {path}");
        };
        seen.insert(path.clone());
        let included = tokenize(&text, Some(&Rc::from(path.as_str())))?;
        let marker = |kind, text: &Rc<str>| Token {
            kind,
            text: text.clone(),
            loc: None,
            ns: None,
        };
        if let Some(alias) = &alias {
            out.push(marker(Kind::Enter, alias));
        }
        expand_includes(included, Some(&files.dirname(&path)), seen, files, out)?;
        if let Some(alias) = &alias {
            out.push(marker(Kind::Leave, alias));
        }
        i += consumed;
    }
    Ok(())
}

/// Rejects privileged instructions at the start of `!asm` lines.
fn check_foundation_asm(token: &Token) -> Result<()> {
    for (offset, raw) in token.text.split('\n').enumerate() {
        let mut line = raw.split(';').next().unwrap_or("").trim();
        while let Some((label, rest)) = line.split_once(':') {
            if !is_label(label) {
                break;
            }
            line = rest.trim_start();
        }
        let mnemonic = line.split_whitespace().next().unwrap_or("").to_ascii_uppercase();
        if matches!(mnemonic.as_str(), "HALT" | "IRET" | "MFSR" | "MTSR") {
            let loc = token.loc.as_ref();
            let at = Loc {
                path: loc.and_then(|l| l.path.clone()),
                line: loc.map_or(0, |l| l.line) + offset as u32 + 1,
                column: 1,
            };
            bail!(
                "{}: privileged instruction {mnemonic} is not allowed in !asm with !abi_compat \"Foundation\"",
                at.format()
            );
        }
    }
    Ok(())
}

/// The result of the first pass over the tokens.
struct Collected {
    main: Vec<Token>,
    functions: Vec<Function>,
    irq_handlers: BTreeMap<u32, String>,
    foundation: bool,
}

fn operand_count(directive: &str) -> Option<u32> {
    match directive {
        "!const" | "!define" | "!var" => Some(if directive == "!var" { 1 } else { 2 }),
        "!undef" | "!keepfn" | "!stack_top" | "!var_base" | "!rodata_base"
        | "!required_stack_size" | "!force_stack_size" => Some(1),
        _ => None,
    }
}

/// The word without the `\` some shells put before `!`.
fn unescape(word: &str) -> &str {
    if word.starts_with("\\!") { &word[1..] } else { word }
}

/// Separates function definitions from the top-level words.
fn collect(
    front: &mut Front,
    tokens: &[Token],
    source_path: Option<&str>,
    implicit_foundation: bool,
) -> Result<Collected> {
    let mut main: Vec<Token> = Vec::new();
    let mut functions: Vec<Function> = Vec::new();
    let mut irq_handlers = BTreeMap::new();
    let mut namespaces: Vec<Rc<str>> = Vec::new();
    // `!abi_compat` must precede any code of its file.
    let mut declarations: Vec<(Option<Rc<str>>, String, u32, Option<Loc>)> = Vec::new();
    if implicit_foundation {
        declarations.push((source_path.map(Rc::from), "Foundation".into(), 1, None));
    }
    let mut files_with_content: BTreeSet<Option<Rc<str>>> = BTreeSet::new();
    let mut operands_pending = 0u32;
    let mut var_value_optional = false;

    let current = |stack: &[Rc<str>]| -> Option<Rc<str>> {
        if stack.is_empty() {
            None
        } else {
            let parts: Vec<&str> = stack.iter().map(|s| &**s).collect();
            Some(Rc::from(parts.join(".")))
        }
    };

    let mut i = 0;
    while i < tokens.len() {
        let token = &tokens[i];
        let word = unescape(token.word());
        if word == "!abi_compat" {
            let loc = token.loc.clone();
            let at = |message: String| match &loc {
                Some(l) => error!("{}: {message}", l.format()),
                None => error!("{message}"),
            };
            let name_token = match tokens.get(i + 1) {
                Some(t) if t.kind == Kind::Word || t.kind == Kind::Asm => t,
                _ => return Err(at("!abi_compat requires an ABI name such as \"Foundation\"".into())),
            };
            let quoted = name_token.word();
            if !(quoted.len() >= 2 && quoted.starts_with('"') && quoted.ends_with('"')) {
                return Err(at(alloc::format!(
                    "!abi_compat ABI name must be a string literal: {}",
                    name_token.text
                )));
            }
            let name = decode_string(quoted)?;
            let mut consumed = 2;
            let mut major = Some(1u32);
            // The optional major is on the directive's line.
            if let Some(t) = tokens.get(i + 2).filter(|t| t.kind == Kind::Word) {
                let same_line = matches!((&t.loc, &loc), (Some(a), Some(b))
                    if a.path == b.path && a.line == b.line);
                if same_line {
                    let text = t.word();
                    let hex = text.strip_prefix("0x").or_else(|| text.strip_prefix("0X"));
                    let valid = match hex {
                        Some(h) => !h.is_empty() && h.bytes().all(|c| c.is_ascii_hexdigit()),
                        None => !text.is_empty() && text.bytes().all(|c| c.is_ascii_digit()),
                    };
                    if !valid {
                        return Err(at(alloc::format!(
                            "invalid major version for !abi_compat: {text}"
                        )));
                    }
                    major = match hex {
                        Some(h) => u32::from_str_radix(h, 16).ok(),
                        None => text.parse().ok(),
                    };
                    consumed = 3;
                }
            }
            if name != "bare" && name != "Foundation" {
                return Err(at(alloc::format!(
                    "unknown ABI for !abi_compat: \"{name}\" (expected \"bare\" or \"Foundation\")"
                )));
            }
            if major != Some(1) {
                return Err(at(alloc::format!(
                    "unsupported major version for !abi_compat \"{name}\": {}",
                    tokens.get(i + 2).map_or("", |t| t.word())
                )));
            }
            let path = loc.as_ref().and_then(|l| l.path.clone());
            if files_with_content.contains(&path) || operands_pending != 0 {
                return Err(at("!abi_compat must appear at the top level before any function, code, !namespace, !asm, !data or !db in its file".into()));
            }
            declarations.push((path, name, 1, loc.clone()));
            i += consumed;
            continue;
        }

        // Record which files have code.
        let path = token.loc.as_ref().and_then(|l| l.path.clone());
        match token.kind {
            Kind::Enter | Kind::Leave => {}
            Kind::Asm => {
                files_with_content.insert(path);
            }
            Kind::Word => {
                if operands_pending != 0 {
                    operands_pending -= 1;
                } else {
                    let optional_value = core::mem::take(&mut var_value_optional);
                    if optional_value && is_number(word) {
                    } else if let Some(count) = operand_count(word) {
                        operands_pending = count;
                        var_value_optional = word == "!var";
                    } else if word != "!end" {
                        files_with_content.insert(path);
                    }
                }
            }
        }

        match token.kind {
            Kind::Enter => {
                namespaces.push(token.text.clone());
                i += 1;
                continue;
            }
            Kind::Leave => {
                if namespaces.last() != Some(&token.text) {
                    bail!("mismatched include namespace: {}", token.text);
                }
                namespaces.pop();
                i += 1;
                continue;
            }
            _ => {}
        }
        if word == "!namespace" {
            let name = tokens.get(i + 1).map_or("", |t| t.word());
            if !is_label(name) {
                bail!("!namespace requires a valid namespace name");
            }
            namespaces.push(Rc::from(name));
            i += 2;
            if tokens.get(i).is_some_and(|t| t.is("-")) {
                i += 1;
            }
            continue;
        }
        if word == "!end" && !namespaces.is_empty() {
            namespaces.pop();
            i += 1;
            continue;
        }
        if word == "!data" || word == "!db" {
            let Some(length) = tokens[i + 1..].iter().position(|t| t.is("!end")) else {
                bail!("{word} requires terminating !end");
            };
            let end = i + 1 + length;
            let namespace = current(&namespaces);
            for item in &tokens[i..=end] {
                let mut item = item.clone();
                if item.kind == Kind::Word {
                    item.ns = namespace.clone();
                }
                main.push(item);
            }
            i = end + 1;
            continue;
        }
        if word == "fn" {
            i = collect_function(tokens, i, current(&namespaces), front, &mut functions, &mut irq_handlers)?;
            continue;
        }
        let mut token = token.clone();
        if token.kind == Kind::Word {
            // As in the Python code, the stored word has no `\` prefix.
            if word.len() != token.text.len() {
                token.text = Rc::from(word);
            }
            token.ns = current(&namespaces);
        }
        main.push(token);
        i += 1;
    }
    if let Some(namespace) = current(&namespaces) {
        bail!("unterminated namespace: {namespace}");
    }

    let mut foundation = false;
    if let Some((first_path, abi, major, _)) = declarations.first() {
        foundation = abi == "Foundation";
        let first = first_path.as_deref().unwrap_or("<source>");
        for (path, name, other_major, loc) in &declarations[1..] {
            if (name, other_major) != (abi, major) {
                let prefix = loc.as_ref().map_or(String::new(), |l| l.format() + ": ");
                bail!(
                    "{prefix}!abi_compat mismatch: {} requires \"{name}\" {other_major}, but {first} requires \"{abi}\" {major}",
                    path.as_deref().unwrap_or("<source>")
                );
            }
        }
        if !declarations.iter().any(|d| d.0.as_deref() == source_path) && foundation {
            let prefix = declarations[0].3.as_ref().map_or(String::new(), |l| l.format() + ": ");
            bail!(
                "{prefix}!abi_compat mismatch: {first} requires \"{abi}\" {major}, but the main program {} uses \"bare\" (no !abi_compat)",
                source_path.unwrap_or("<source>")
            );
        }
    }
    Ok(Collected {
        main,
        functions,
        irq_handlers,
        foundation,
    })
}

/// `fn name (args) : body ;` starting at `i`; returns the position after it.
fn collect_function(
    tokens: &[Token],
    i: usize,
    namespace: Option<Rc<str>>,
    front: &mut Front,
    functions: &mut Vec<Function>,
    irq_handlers: &mut BTreeMap<u32, String>,
) -> Result<usize> {
    let Some(name_token) = tokens.get(i + 1) else {
        bail!("fn requires a name");
    };
    let name = name_token.word();
    if !is_label(name) {
        bail!("invalid function name: {}", name_token.text);
    }
    let mut j = i + 2;
    let mut args: Vec<Rc<str>> = Vec::new();
    // The tokenizer always splits `(` and `)` off, so there is one form.
    if !tokens.get(j).is_some_and(|t| t.is("(")) {
        bail!("fn requires argument list in parentheses");
    }
    j += 1;
    while j < tokens.len() && !tokens[j].is(")") {
        args.push(tokens[j].text.clone());
        j += 1;
    }
    if j >= tokens.len() {
        bail!("unterminated function argument list");
    }
    j += 1;
    if !tokens.get(j).is_some_and(|t| t.is(":")) {
        bail!("fn requires ':' after argument list");
    }
    j += 1;
    let mut body: Vec<Token> = Vec::new();
    while j < tokens.len() && !tokens[j].is(";") {
        body.push(tokens[j].clone());
        j += 1;
    }
    if j >= tokens.len() {
        bail!("function body not terminated with ';'");
    }

    // Local and argument names in the body become markers.
    let replace = |body: &mut Vec<Token>, name: &str, marker: String| {
        let marker: Rc<str> = Rc::from(marker);
        for token in body.iter_mut() {
            if token.is(name) {
                *token = Token {
                    kind: Kind::Word,
                    text: marker.clone(),
                    loc: None,
                    ns: None,
                };
            }
        }
    };
    let mut locals: Vec<(Rc<str>, Option<i32>)> = Vec::new();
    let mut k = 0;
    while k < body.len() {
        if !body[k].is("local") {
            k += 1;
            continue;
        }
        let Some(token) = body.get(k + 1) else {
            bail!("local requires a name");
        };
        let local: Rc<str> = token.text.clone();
        if !is_label(token.word()) {
            bail!("invalid local name: {local}");
        }
        let mut init = None;
        let mut consumed = 2;
        if let Some(value) = body.get(k + 2).filter(|t| is_number(t.word())) {
            init = Some(parse_number(value.word())?);
            consumed = 3;
        }
        let marker = alloc::format!("__LOCAL_{}", locals.len());
        locals.push((local.clone(), init));
        replace(&mut body, &local, marker);
        body.drain(k..k + consumed);
    }
    for (index, arg) in args.iter().enumerate() {
        replace(&mut body, arg, alloc::format!("__ARG_{index}"));
    }

    let internal: Rc<str> = Rc::from(internal_name(namespace.as_deref(), name));
    let symbol = (namespace.clone(), name.to_string());
    if front.function_symbols.contains_key(&symbol) || functions.iter().any(|f| f.internal == internal) {
        bail!("duplicate function: {name}");
    }
    front.function_symbols.insert(symbol, internal.clone());

    if namespace.is_none() {
        if let Some(digits) = name.strip_prefix("irq") {
            if !digits.is_empty() && digits.bytes().all(|c| c.is_ascii_digit()) {
                let number = digits.parse::<u32>().ok().filter(|&n| n <= 15);
                let Some(number) = number else {
                    bail!("IRQ handler number must be 0..15: {name}");
                };
                if !args.is_empty() {
                    bail!("IRQ handler must not have arguments: {name}");
                }
                if irq_handlers.insert(number, name.to_string()).is_some() {
                    bail!("duplicate IRQ handler: {name}");
                }
            }
        }
    }
    functions.push(Function {
        internal,
        source_name: Rc::from(name),
        args,
        body,
        locals,
        namespace,
        loc: name_token.loc.clone(),
    });
    Ok(j + 1)
}

impl Front {
    fn emit(&mut self, op: Op, arg: Arg, loc: &Option<Loc>) {
        self.instructions.push(Instruction {
            op,
            arg,
            loc: loc.clone(),
        });
    }

    fn new_label(&mut self, kind: &str) -> Rc<str> {
        let label = alloc::format!("__solc_{kind}_{}", self.label_counter);
        self.label_counter += 1;
        Rc::from(label)
    }

    fn intern(&mut self, token: &str) -> Result<u32> {
        let utf16 = token.starts_with("u16\"");
        let text = decode_string(token)?;
        if let Some(&address) = self.strings.get(&(utf16, text.clone())) {
            return Ok(address);
        }
        let data = if utf16 {
            let mut data: Vec<u8> = text.encode_utf16().flat_map(u16::to_be_bytes).collect();
            data.extend_from_slice(&[0, 0]);
            data
        } else {
            let mut data = text.as_bytes().to_vec();
            data.push(0);
            data
        };
        let address = self.next_string;
        self.next_string = address.wrapping_add(data.len() as u32);
        self.strings.insert((utf16, text), address);
        self.read_only_data.push((address, data));
        Ok(address)
    }

    /// `>name`: stores to a local, argument or variable.
    fn store(&mut self, name: &str, scope: Option<&Scope>, namespace: Option<&str>, loc: &Option<Loc>) -> bool {
        let slot = scope.and_then(|scope| {
            let local = scope.locals.iter().position(|(n, _)| &**n == name);
            local.map(|i| (Op::LocalAddr, i as i64)).or_else(|| {
                let arg = scope.args.iter().position(|n| &**n == name);
                arg.map(|i| (Op::ArgAddr, i as i64))
            })
        });
        let target = slot.or_else(|| {
            resolve(&self.variables, name, namespace).map(|&a| (Op::Push, a as i64))
        });
        let Some((op, value)) = target else {
            return false;
        };
        self.emit(op, Arg::Int(value), loc);
        self.emit(Op::St, Arg::None, loc);
        true
    }

    /// Compiles `words` from `start` until one of `stops` (not consumed).
    fn words(
        &mut self,
        words: &mut Vec<Token>,
        start: usize,
        scope: Option<&Scope>,
        namespace: Option<&str>,
        stops: &[&str],
    ) -> Result<usize> {
        let mut i = start;
        while i < words.len() {
            if stops.iter().any(|s| words[i].is(s)) {
                return Ok(i);
            }
            let token = words[i].clone();
            let loc = token.loc.clone();
            if token.kind == Kind::Asm {
                self.emit(Op::Asm, Arg::Text(token.text.clone()), &loc);
                i += 1;
                continue;
            }
            if self.macros.contains_key(token.word()) {
                let expansion = self.expand_macro(&token.text)?;
                words[i] = expansion;
                continue;
            }
            self.word(words, &mut i, &token, scope, namespace)?;
        }
        Ok(i)
    }

    /// Follows a chain of macros; each has a one-token value.
    fn expand_macro(&self, name: &Rc<str>) -> Result<Token> {
        let mut seen: Vec<Rc<str>> = Vec::new();
        let mut name = name.clone();
        loop {
            if seen.contains(&name) {
                bail!("circular macro detected: {name}");
            }
            let value = &self.macros[&name];
            if value.kind != Kind::Word || !self.macros.contains_key(&value.text) {
                return Ok(value.clone());
            }
            seen.push(core::mem::replace(&mut name, value.text.clone()));
        }
    }

    /// One word (or one `if` / `while` block / directive) at `words[*i]`.
    fn word(
        &mut self,
        words: &mut Vec<Token>,
        i: &mut usize,
        token: &Token,
        scope: Option<&Scope>,
        namespace: Option<&str>,
    ) -> Result<()> {
        let loc = token.loc.clone();
        let raw = token.word();
        let ns: Option<Rc<str>> = token.ns.clone().or_else(|| namespace.map(Rc::from));
        let ns = ns.as_deref();
        let fail = |message: String| match &loc {
            Some(l) => error!("{}: {message}", l.format()),
            None => error!("{message}"),
        };
        match raw {
            ";" => {
                *i += 1;
                return Ok(());
            }
            "if" => {
                let false_label = self.new_label("if_false");
                self.emit(Op::Jnz, Arg::Text(false_label.clone()), &loc);
                *i = self.words(words, *i + 1, scope, namespace, &["else", "end"])?;
                if *i >= words.len() {
                    return Err(fail("if requires terminating end".into()));
                }
                let terminated = self
                    .instructions
                    .last()
                    .is_some_and(|x| matches!(x.op, Op::Ret | Op::Retn | Op::Halt));
                if words[*i].is("else") {
                    let mut end_label = None;
                    if !terminated {
                        let label = self.new_label("if_end");
                        self.emit(Op::Jmp, Arg::Text(label.clone()), &loc);
                        end_label = Some(label);
                    }
                    self.labels.insert(false_label.to_string(), self.instructions.len());
                    *i = self.words(words, *i + 1, scope, namespace, &["end"])?;
                    if *i >= words.len() || !words[*i].is("end") {
                        return Err(fail("else requires terminating end".into()));
                    }
                    if let Some(label) = end_label {
                        self.labels.insert(label.to_string(), self.instructions.len());
                    }
                } else {
                    if !words[*i].is("end") {
                        return Err(fail(alloc::format!("unexpected token in if block: {}", words[*i].text)));
                    }
                    self.labels.insert(false_label.to_string(), self.instructions.len());
                }
                *i += 1;
                return Ok(());
            }
            "while" => {
                let start = self.new_label("while_start");
                self.labels.insert(start.to_string(), self.instructions.len());
                *i = self.words(words, *i + 1, scope, namespace, &["end"])?;
                if *i >= words.len() || !words[*i].is("end") {
                    return Err(fail("while requires terminating end".into()));
                }
                self.emit(Op::Jz, Arg::Text(start), &loc);
                *i += 1;
                return Ok(());
            }
            "else" | "end" => return Err(fail(alloc::format!("unexpected token: {raw}"))),
            "jmp" | "jz" | "jnz" => {
                return Err(fail(alloc::format!("raw jumps are hidden; use if/else/while/end: {raw}")));
            }
            _ => {}
        }
        if raw.starts_with('@') {
            return Err(fail("labels are hidden; use if/else/while/end".into()));
        }
        let word = unescape(raw);
        if word.starts_with('!') {
            if scope.is_some() {
                return Err(fail(alloc::format!("directives inside function not supported: {word}")));
            }
            return self.directive(words, i, word, &loc, ns);
        }
        if let Some(name) = word.strip_prefix('>') {
            if !is_qualified(name) {
                bail!("invalid variable name for store: {name}");
            }
            if !self.store(name, scope, ns, &loc) {
                return Err(fail(alloc::format!("undefined variable: {name}")));
            }
        } else if (word.starts_with('"') || word.starts_with("u16\"")) && word.ends_with('"') {
            let address = self.intern(word)?;
            self.emit(Op::Push, Arg::Int(address as i64), &loc);
        } else if let Some(&op) = SIMPLE_OPS.iter().find(|op| op.name() == word) {
            self.emit(op, Arg::None, &loc);
        } else if let Some(function) = resolve(&self.function_symbols, word, ns) {
            let function = function.clone();
            self.emit(Op::Call, Arg::Text(function), &loc);
        } else if let Some(&value) = resolve(&self.constants, word, ns) {
            self.emit(Op::Push, Arg::Int(value as i64), &loc);
        } else if let Some(&address) = resolve(&self.variables, word, ns) {
            self.emit(Op::Push, Arg::Int(address as i64), &loc);
            self.emit(Op::Ld, Arg::None, &loc);
        } else if word.starts_with("__ARG_") {
            let Some(scope) = scope else {
                return Err(fail("argument marker found outside function body".into()));
            };
            let index = word.rsplit("__ARG_").next().and_then(|s| s.parse::<u32>().ok());
            let Some(index) = index else {
                return Err(fail(alloc::format!("invalid ARG marker in function {}: {word}", scope.func)));
            };
            self.emit(Op::Arg, Arg::Int(index as i64), &loc);
        } else if word.starts_with("__LOCAL_") {
            let Some(scope) = scope else {
                return Err(fail("local marker found outside function body".into()));
            };
            let index = word.rsplit("__LOCAL_").next().and_then(|s| s.parse::<u32>().ok());
            let Some(index) = index else {
                return Err(fail(alloc::format!("invalid LOCAL marker in function {}: {word}", scope.func)));
            };
            self.emit(Op::LocalAddr, Arg::Int(index as i64), &loc);
            self.emit(Op::Ld, Arg::None, &loc);
        } else if is_number(word) {
            let value = parse_number(word)?;
            self.emit(Op::Push, Arg::Int(value as i64), &loc);
        } else {
            return Err(fail(alloc::format!("unknown word: {word}")));
        }
        *i += 1;
        Ok(())
    }

    fn directive(
        &mut self,
        words: &[Token],
        i: &mut usize,
        word: &str,
        loc: &Option<Loc>,
        ns: Option<&str>,
    ) -> Result<()> {
        let fail = |message: String| match loc {
            Some(l) => error!("{}: {message}", l.format()),
            None => error!("{message}"),
        };
        let operand = |offset: usize| words.get(*i + offset);
        let symbol = |name: &str| (ns.map(Rc::from), name.to_string());
        let consumed = match word {
            "!keepfn" => {
                let Some(name) = operand(1).map(|t| t.word()) else {
                    bail!("!keepfn requires a function name");
                };
                if !is_qualified(name) {
                    bail!("invalid function name for !keepfn: {name}");
                }
                // The operand also counts as a call, which keeps the function.
                if resolve(&self.function_symbols, name, ns).is_none() {
                    return Err(fail(alloc::format!("unknown function for !keepfn: {name}")));
                }
                2
            }
            "!stack_top" | "!var_base" | "!rodata_base" => {
                let Some(value) = operand(1) else {
                    bail!("{word} requires an address");
                };
                let seen = match word {
                    "!stack_top" => &mut self.seen_stack_top,
                    "!var_base" => &mut self.seen_var_base,
                    _ => &mut self.seen_rodata_base,
                };
                if core::mem::replace(seen, true) {
                    bail!("{word} may only be specified once");
                }
                let value = parse_address(word, value.word())?;
                // Options have precedence over directives.
                match word {
                    "!stack_top" if !self.stack_top_given => self.stack_top = value,
                    "!var_base" if !self.var_base_given => {
                        self.var_base = value;
                        self.next_var = value;
                    }
                    "!rodata_base" if !self.rodata_base_given => {
                        self.rodata_base = value;
                        self.next_string = value;
                    }
                    _ => {}
                }
                2
            }
            "!const" => {
                let (Some(name), Some(value)) = (operand(1), operand(2)) else {
                    bail!("!const requires a name and a value");
                };
                if !is_label(name.word()) {
                    bail!("invalid constant name: {}", name.text);
                }
                if !is_number(value.word()) {
                    bail!("invalid constant value: {}", value.text);
                }
                let value = parse_number(value.word())?;
                if self.constants.insert(symbol(name.word()), value).is_some() {
                    bail!("duplicate constant: {}", name.text);
                }
                3
            }
            "!var" => {
                let Some(name) = operand(1) else {
                    bail!("!var requires a name and optional initial value");
                };
                if !is_label(name.word()) {
                    bail!("invalid variable name: {}", name.text);
                }
                let mut init = 0;
                let mut consumed = 2;
                if let Some(value) = operand(2).filter(|t| is_number(t.word())) {
                    init = parse_number(value.word())?;
                    consumed = 3;
                }
                let key = symbol(name.word());
                if self.variables.contains_key(&key) {
                    bail!("duplicate variable: {}", name.text);
                }
                let address = self.next_var;
                self.next_var = address.wrapping_add(4);
                self.variables.insert(key, address);
                self.emit(Op::Push, Arg::Int(init as i64), loc);
                self.emit(Op::Push, Arg::Int(address as i64), loc);
                self.emit(Op::St, Arg::None, loc);
                consumed
            }
            "!define" => {
                let (Some(name), Some(value)) = (operand(1), operand(2)) else {
                    bail!("!define requires a name and a value");
                };
                if !is_label(name.word()) {
                    bail!("invalid macro name: {}", name.text);
                }
                if self.macros.contains_key(&name.text) {
                    bail!("duplicate macro: {}", name.text);
                }
                self.macros.insert(name.text.clone(), value.clone());
                3
            }
            "!undef" => {
                let Some(name) = operand(1) else {
                    return Err(fail("!undef requires a macro name".into()));
                };
                if !is_label(name.word()) {
                    return Err(fail(alloc::format!("invalid macro name for !undef: {}", name.text)));
                }
                self.macros.remove(&name.text);
                2
            }
            "!required_stack_size" | "!force_stack_size" => {
                let Some(size) = operand(1) else {
                    return Err(fail(alloc::format!("{word} requires a byte size")));
                };
                if !is_number(size.word()) {
                    return Err(fail(alloc::format!("invalid byte size for {word}: {}", size.text)));
                }
                let value = parse_number(size.word())?;
                if value < 0 {
                    return Err(fail(alloc::format!("{word} must be non-negative")));
                }
                let value = value as u32;
                let exceeds = || fail("required stack size exceeds forced stack size".into());
                if word == "!required_stack_size" {
                    if self.required_stack_size.is_some() {
                        return Err(fail("!required_stack_size may only be specified once".into()));
                    }
                    if self.forced_stack_size && value > self.stack_size {
                        return Err(exceeds());
                    }
                    self.required_stack_size = Some(value);
                } else {
                    if self.forced_stack_size {
                        return Err(fail("!force_stack_size may only be specified once".into()));
                    }
                    self.forced_stack_size = true;
                    self.stack_size = value;
                    if self.required_stack_size.is_some_and(|r| r > value) {
                        return Err(exceeds());
                    }
                }
                2
            }
            "!data" | "!db" => {
                let Some(length) = words[*i + 1..].iter().position(|t| t.is("!end")) else {
                    bail!("{word} requires terminating !end");
                };
                let bytes = word == "!db";
                if !bytes {
                    self.next_string = self.next_string.wrapping_add(3) & !3;
                }
                let mut data = Vec::new();
                for token in &words[*i + 1..*i + 1 + length] {
                    if !is_number(token.word()) {
                        bail!("invalid data token for {word}: {}", token.text);
                    }
                    let value = parse_number(token.word())?;
                    if bytes {
                        data.push(value as u8);
                    } else {
                        data.extend_from_slice(&value.to_be_bytes());
                    }
                }
                let address = self.next_string;
                self.next_string = address.wrapping_add(data.len() as u32);
                self.read_only_data.push((address, data));
                length + 2
            }
            _ => return Err(fail(alloc::format!("unsupported directive: {word}"))),
        };
        *i += consumed;
        Ok(())
    }
}

/// The names of the functions `words` mention.
fn called<'a>(front: &Front, words: &[Token], namespace: Option<&str>, out: &mut Vec<Rc<str>>) {
    for token in words.iter().filter(|t| t.kind == Kind::Word) {
        let ns = token.ns.as_deref().or(namespace);
        if let Some(function) = resolve(&front.function_symbols, unescape(&token.text), ns) {
            out.push(function.clone());
        }
    }
}

pub fn compile_program(
    source: &str,
    source_path: Option<&str>,
    options: &Options,
    files: &dyn Files,
    warnings: &mut Vec<String>,
) -> Result<Program> {
    let mut front = Front {
        var_base: options.var_base.unwrap_or(0x0010_0000),
        rodata_base: options.rodata_base.unwrap_or(STRING_POOL_BASE),
        stack_top: options.stack_top.unwrap_or(0x000F_FFFC),
        var_base_given: options.var_base.is_some(),
        rodata_base_given: options.rodata_base.is_some(),
        stack_top_given: options.stack_top.is_some(),
        stack_size: STACK_SIZE_BYTES,
        ..Front::default()
    };
    front.next_var = front.var_base;
    front.next_string = front.rodata_base;

    let main_path: Option<Rc<str>> = source_path.map(Rc::from);
    let base = source_path.map(|p| files.dirname(&files.absolute(p)));
    let mut tokens = Vec::new();
    expand_includes(
        tokenize(source, main_path.as_ref())?,
        base.as_deref(),
        &mut BTreeSet::new(),
        files,
        &mut tokens,
    )?;

    let Collected {
        mut main,
        mut functions,
        irq_handlers,
        foundation,
    } = collect(&mut front, &tokens, source_path, options.foundation)?;

    if foundation {
        if let Some(handler) = irq_handlers.values().next() {
            let loc = functions
                .iter()
                .find(|f| &*f.internal == handler.as_str())
                .and_then(|f| f.loc.as_ref());
            let prefix = loc.map_or(String::new(), |l| l.format() + ": ");
            bail!("{prefix}IRQ handler functions are not allowed with !abi_compat \"Foundation\": {handler}");
        }
        for token in tokens.iter().filter(|t| t.kind == Kind::Asm) {
            check_foundation_asm(token)?;
        }
        if !front.stack_top_given {
            front.stack_top = FOUNDATION_STACK_TOP;
        }
        front.stack_size = FOUNDATION_STACK_SIZE_BYTES;
    }

    // Emit only the functions reachable from the top-level program.
    if !options.keep_unused_functions {
        let by_name: BTreeMap<&str, &Function> = functions.iter().map(|f| (&*f.internal, f)).collect();
        let mut pending = Vec::new();
        called(&front, &main, None, &mut pending);
        pending.extend(irq_handlers.values().map(|n| Rc::from(n.as_str())));
        let mut reachable: BTreeSet<Rc<str>> = BTreeSet::new();
        while let Some(name) = pending.pop() {
            if !reachable.insert(name.clone()) {
                continue;
            }
            if let Some(function) = by_name.get(&*name) {
                called(&front, &function.body, function.namespace.as_deref(), &mut pending);
            }
        }
        let unused: BTreeMap<&str, &Function> =
            by_name.into_iter().filter(|(n, _)| !reachable.contains(*n)).collect();
        for function in unused.values() {
            let prefix = function.loc.as_ref().map_or(String::new(), |l| l.format() + ": ");
            warnings.push(alloc::format!("{prefix}unused function: {}", function.source_name));
        }
        drop(unused);
        functions.retain(|f| reachable.contains(&f.internal));
    }

    front.words(&mut main, 0, None, None, &[])?;
    if !functions.is_empty() {
        front.emit(Op::Halt, Arg::None, &None);
    }

    let mut metadata = BTreeMap::new();
    for function in &mut functions {
        let name = function.internal.to_string();
        if front.labels.insert(name.clone(), front.instructions.len()).is_some() {
            bail!("label/function name conflict: {name}");
        }
        let start = front.instructions.len();
        let init_loc = function.body.first().and_then(|t| t.loc.clone());
        for (index, (_, init)) in function.locals.iter().enumerate() {
            if let Some(value) = init {
                front.emit(Op::Push, Arg::Int(*value as i64), &init_loc);
                front.emit(Op::LocalAddr, Arg::Int(index as i64), &init_loc);
                front.emit(Op::St, Arg::None, &init_loc);
            }
        }
        let scope = Scope {
            func: &function.internal,
            locals: &function.locals,
            args: &function.args,
        };
        front.words(&mut function.body, 0, Some(&scope), function.namespace.as_deref(), &[])?;
        if front.instructions.len() == start
            || !matches!(front.instructions.last().map(|x| x.op), Some(Op::Ret | Op::Retn))
        {
            front.emit(Op::Retn, Arg::None, &None);
        }
        metadata.insert(
            name,
            FunctionMeta {
                argcount: function.args.len() as u32,
                n_locals: function.locals.len() as u32,
            },
        );
    }

    Ok(Program {
        instructions: front.instructions,
        labels: front.labels,
        functions: metadata,
        read_only_data: front.read_only_data,
        irq_handlers,
        stack_size: front.stack_size,
        required_stack_size: front.required_stack_size,
        stack_top: front.stack_top,
        var_base: front.var_base,
        rodata_base: front.rodata_base,
        var_end: front.next_var,
        foundation,
        explicit_var_base: front.var_base_given || front.seen_var_base,
        explicit_rodata_base: front.rodata_base_given || front.seen_rodata_base,
    })
}
