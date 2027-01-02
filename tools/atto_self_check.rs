//! Runs the `self_check()` of every `.atto` file in `src` and `formal`. The same tool is in
//! every AttoXP repository.
//! For each module it requires that:
//! 1. every name and type is right, also in code that does not run;
//! 2. `self_check()` returns true and calls every rule;
//! 3. it fails when any one clause is taken out of a rule, so that it notices a
//!    rule that became weaker. A clause is an operand of `&&` or `||`, or a whole
//!    `if`. Stopping with an error, such as an overflow, counts as failing.
//!
//! Evidence class: a reference evaluator for a small part of AttoLang, not the
//! compiler. It knows `define module`, `fnc`, `int`, `bool`, `if`, `return`, calls and
//! operators. Anything else is an error, and so is a file without a `self_check()`, unless
//! the file is named with `--except`. An exception that is not needed is an error. Integers are 64 bits wide
//! and an overflow is an error. A result here says nothing about the C runtime, which
//! does not use these rules.
//!
//! rustc --edition=2021 --test tools/atto_self_check.rs -o self_check_tests
//! rustc --edition=2021 tools/atto_self_check.rs -o self_check && ./self_check --all
use std::collections::{BTreeMap, BTreeSet};
use std::env;
use std::fmt;
use std::fs;
use std::process::{Command, ExitCode};

const MAX_SOURCE_BYTES: u64 = 256 * 1024;
const MAX_NESTING: usize = 64;
const MAX_CALLS: usize = 10_000;

type Result<T> = std::result::Result<T, String>;

#[derive(Clone, Copy, Debug, PartialEq)]
enum Value {
    Int(i64),
    Bool(bool),
}

#[derive(Clone, Debug)]
enum Expr {
    Literal(Value),
    Name(String),
    Unary(&'static str, Box<Expr>),
    Binary(&'static str, Box<Expr>, Box<Expr>),
    Call(String, Vec<Expr>),
}

#[derive(Clone, Debug)]
enum Statement {
    Return(Expr),
    If(Expr, Vec<Statement>),
}

#[derive(Clone, Debug)]
struct Function {
    parameters: Vec<(String, String)>,
    result: String,
    body: Vec<Statement>,
}

type Module = BTreeMap<String, Function>;

impl fmt::Display for Expr {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        match self {
            Expr::Literal(Value::Int(n)) => write!(f, "{n}"),
            Expr::Literal(Value::Bool(b)) => write!(f, "{b}"),
            Expr::Name(name) => write!(f, "{name}"),
            Expr::Unary(op, e) => write!(f, "{op}{e}"),
            Expr::Binary(op, l, r) => write!(f, "({l} {op} {r})"),
            Expr::Call(name, arguments) => {
                let list: Vec<String> = arguments.iter().map(Expr::to_string).collect();
                write!(f, "{name}({})", list.join(", "))
            }
        }
    }
}

/* ---- Reading ---- */

const SYMBOLS: [&str; 20] = [
    "&&", "||", "==", "!=", "<=", ">=", "<", ">", "!", "+", "-", "*", "(", ")", "{", "}", ",", ";", ":", "=",
];
const KEYWORDS: [&str; 15] = [
    "define", "module", "as", "end", "pub", "fnc", "return", "if", "then", "else", "fi", "true", "false", "let", "mut",
];
/// From the loosest to the tightest.
const LEVELS: [&[&str]; 6] =
    [&["||"], &["&&"], &["==", "!="], &["<=", ">=", "<", ">"], &["+", "-"], &["*"]];

fn tokens(text: &str) -> Result<Vec<(usize, String)>> {
    let mut found = Vec::new();
    for (index, line) in text.lines().enumerate() {
        let mut rest = line.split("//").next().unwrap_or("").trim_start();
        while let Some(first) = rest.chars().next() {
            let size = if first.is_ascii_alphanumeric() || first == '_' {
                rest.find(|c: char| !c.is_ascii_alphanumeric() && c != '_').unwrap_or(rest.len())
            } else {
                SYMBOLS
                    .iter()
                    .find(|s| rest.starts_with(**s))
                    .ok_or_else(|| format!("line {}: unsupported character {first:?}", index + 1))?
                    .len()
            };
            found.push((index + 1, rest[..size].to_owned()));
            rest = rest[size..].trim_start();
        }
    }
    Ok(found)
}

struct Parser {
    tokens: Vec<(usize, String)>,
    at: usize,
    nesting: usize,
}

impl Parser {
    fn peek(&self) -> &str {
        self.tokens.get(self.at).map_or("", |(_, t)| t)
    }

    fn error<T>(&self, expected: &str) -> Result<T> {
        let line = self.tokens.get(self.at).or(self.tokens.last()).map_or(1, |(line, _)| *line);
        let found = if self.at < self.tokens.len() { self.peek() } else { "the end of the file" };
        Err(format!("line {line}: expected {expected}, found {found}"))
    }

    fn accept(&mut self, token: &str) -> bool {
        let same = self.peek() == token;
        self.at += usize::from(same);
        same
    }

    fn expect(&mut self, token: &str) -> Result<()> {
        if self.accept(token) { Ok(()) } else { self.error(token) }
    }

    fn name(&mut self) -> Result<String> {
        let token = self.peek().to_owned();
        if KEYWORDS.contains(&token.as_str())
            || !token.starts_with(|c: char| c.is_ascii_alphabetic() || c == '_')
        {
            return self.error("a name");
        }
        self.at += 1;
        Ok(token)
    }

    fn type_name(&mut self) -> Result<String> {
        match self.peek() {
            "int" | "bool" => self.name(),
            _ => self.error("int or bool"),
        }
    }

    fn module(&mut self) -> Result<Module> {
        self.expect("define")?;
        self.expect("module")?;
        self.name()?;
        self.expect("as")?;
        let mut module = Module::new();
        while !self.accept("end") {
            self.accept("pub");
            self.expect("fnc")?;
            let name = self.name()?;
            let function = self.function()?;
            if module.insert(name.clone(), function).is_some() {
                return Err(format!("{name} is defined twice"));
            }
        }
        if self.at < self.tokens.len() {
            return self.error("the end of the file");
        }
        Ok(module)
    }

    fn function(&mut self) -> Result<Function> {
        let mut parameters: Vec<(String, String)> = Vec::new();
        self.expect("(")?;
        while !self.accept(")") {
            if !parameters.is_empty() {
                self.expect(",")?;
            }
            let kind = self.type_name()?;
            let name = self.name()?;
            if parameters.iter().any(|(_, other)| *other == name) {
                return Err(format!("the parameter {name} is defined twice"));
            }
            parameters.push((kind, name));
        }
        self.expect(":")?;
        let result = self.type_name()?;
        self.expect("{")?;
        let body = self.statements("}")?;
        Ok(Function { parameters, result, body })
    }

    fn statements(&mut self, end: &str) -> Result<Vec<Statement>> {
        let mut body = Vec::new();
        while !self.accept(end) {
            if self.accept("return") {
                body.push(Statement::Return(self.expression(0)?));
                self.expect(";")?;
                continue;
            }
            if !self.accept("if") {
                return self.error("return or if");
            }
            self.enter()?;
            let condition = self.expression(0)?;
            /* `if c; then ... fi` or `if (c) { ... } fi` */
            let inner = if self.accept("{") {
                let inner = self.statements("}")?;
                self.expect("fi")?;
                inner
            } else {
                self.expect(";")?;
                self.expect("then")?;
                self.statements("fi")?
            };
            self.nesting -= 1;
            body.push(Statement::If(condition, inner));
        }
        Ok(body)
    }

    fn enter(&mut self) -> Result<()> {
        self.nesting += 1;
        if self.nesting > MAX_NESTING { self.error("less nesting") } else { Ok(()) }
    }

    fn expression(&mut self, level: usize) -> Result<Expr> {
        let Some(operators) = LEVELS.get(level) else {
            return self.unary();
        };
        let mut left = self.expression(level + 1)?;
        while let Some(operator) = operators.iter().find(|o| **o == self.peek()) {
            self.at += 1;
            left = Expr::Binary(operator, Box::new(left), Box::new(self.expression(level + 1)?));
        }
        Ok(left)
    }

    fn unary(&mut self) -> Result<Expr> {
        self.enter()?;
        let found = if self.accept("!") {
            Expr::Unary("!", Box::new(self.unary()?))
        } else if self.accept("-") {
            Expr::Unary("-", Box::new(self.unary()?))
        } else if self.accept("(") {
            let inner = self.expression(0)?;
            self.expect(")")?;
            inner
        } else if self.accept("true") {
            Expr::Literal(Value::Bool(true))
        } else if self.accept("false") {
            Expr::Literal(Value::Bool(false))
        } else if self.peek().starts_with(|c: char| c.is_ascii_digit()) {
            let Ok(number) = self.peek().parse() else {
                return self.error("a 64-bit number");
            };
            self.at += 1;
            Expr::Literal(Value::Int(number))
        } else {
            let name = self.name()?;
            if self.accept("(") {
                let mut arguments = Vec::new();
                while !self.accept(")") {
                    if !arguments.is_empty() {
                        self.expect(",")?;
                    }
                    arguments.push(self.expression(0)?);
                }
                Expr::Call(name, arguments)
            } else {
                Expr::Name(name)
            }
        };
        self.nesting -= 1;
        Ok(found)
    }
}

fn parse(text: &str) -> Result<Module> {
    Parser { tokens: tokens(text)?, at: 0, nesting: 0 }.module()
}

/* ---- Names and types ---- */

fn check_types(module: &Module) -> Result<()> {
    for (name, function) in module {
        check_body(module, function, &function.body).map_err(|e| format!("{name}: {e}"))?;
        if !matches!(function.body.last(), Some(Statement::Return(_))) {
            return Err(format!("{name} does not end with a return"));
        }
    }
    Ok(())
}

fn check_body(module: &Module, function: &Function, body: &[Statement]) -> Result<()> {
    body.iter().try_for_each(|statement| match statement {
        Statement::Return(value) => require(module, function, value, &function.result),
        Statement::If(condition, inner) => {
            require(module, function, condition, "bool")?;
            check_body(module, function, inner)
        }
    })
}

fn require(module: &Module, function: &Function, expr: &Expr, kind: &str) -> Result<()> {
    let found = type_of(module, function, expr)?;
    if found == kind { Ok(()) } else { Err(format!("{expr} has type {found} and not {kind}")) }
}

fn type_of<'a>(module: &'a Module, function: &'a Function, expr: &Expr) -> Result<&'a str> {
    let require = |e: &Expr, kind: &str| require(module, function, e, kind);
    Ok(match expr {
        Expr::Literal(Value::Int(_)) => "int",
        Expr::Literal(Value::Bool(_)) => "bool",
        Expr::Name(name) => match function.parameters.iter().find(|(_, other)| other == name) {
            Some((kind, _)) => kind,
            None => return Err(format!("{name} is not defined")),
        },
        Expr::Unary(operator, e) => {
            let kind = if *operator == "!" { "bool" } else { "int" };
            require(e, kind)?;
            kind
        }
        Expr::Binary(operator, l, r) => {
            let operands = match *operator {
                "&&" | "||" => "bool",
                "==" | "!=" => type_of(module, function, l)?,
                _ => "int",
            };
            require(l, operands)?;
            require(r, operands)?;
            if matches!(*operator, "+" | "-" | "*") { "int" } else { "bool" }
        }
        Expr::Call(name, arguments) => {
            let called = module.get(name).ok_or_else(|| format!("{name} is not defined"))?;
            if called.parameters.len() != arguments.len() {
                return Err(format!("{expr} has the wrong number of arguments"));
            }
            called.parameters.iter().zip(arguments).try_for_each(|((kind, _), e)| require(e, kind))?;
            &called.result
        }
    })
}

/* ---- Running ---- */

struct Run<'a> {
    module: &'a Module,
    called: BTreeSet<&'a str>,
    calls: usize,
    depth: usize,
}

type Scope<'a> = BTreeMap<&'a str, Value>;

/// Runs a module that passed `check_types`.
impl<'a> Run<'a> {
    fn call(&mut self, name: &str, arguments: &[Value]) -> Result<Value> {
        let (name, function) =
            self.module.get_key_value(name).ok_or_else(|| format!("{name} is not defined"))?;
        self.called.insert(name);
        self.calls += 1;
        if self.calls > MAX_CALLS || self.depth >= MAX_NESTING {
            return Err(format!("{name} makes too many calls"));
        }
        let names = function.parameters.iter().map(|(_, name)| name.as_str());
        let scope: Scope = names.zip(arguments.iter().copied()).collect();
        self.depth += 1;
        let value = self.body(&function.body, &scope)?;
        self.depth -= 1;
        value.ok_or_else(|| format!("{name} ends without a return"))
    }

    fn body(&mut self, body: &[Statement], scope: &Scope) -> Result<Option<Value>> {
        for statement in body {
            match statement {
                Statement::Return(value) => return self.value(value, scope).map(Some),
                Statement::If(condition, inner) => {
                    if self.truth(condition, scope)? {
                        if let Some(value) = self.body(inner, scope)? {
                            return Ok(Some(value));
                        }
                    }
                }
            }
        }
        Ok(None)
    }

    fn truth(&mut self, expr: &Expr, scope: &Scope) -> Result<bool> {
        match self.value(expr, scope)? {
            Value::Bool(b) => Ok(b),
            Value::Int(_) => Err(format!("{expr} is not a bool")),
        }
    }

    fn value(&mut self, expr: &Expr, scope: &Scope) -> Result<Value> {
        let overflow = || format!("{expr} overflows");
        Ok(match expr {
            Expr::Literal(value) => *value,
            Expr::Name(name) => *scope.get(name.as_str()).ok_or_else(|| format!("{name} is not defined"))?,
            Expr::Call(name, arguments) => {
                let values: Result<Vec<Value>> = arguments.iter().map(|a| self.value(a, scope)).collect();
                self.call(name, &values?)?
            }
            Expr::Unary("!", e) => Value::Bool(!self.truth(e, scope)?),
            Expr::Unary(_, e) => match self.value(e, scope)? {
                Value::Int(n) => Value::Int(n.checked_neg().ok_or_else(overflow)?),
                Value::Bool(_) => return Err(format!("{expr} negates a bool")),
            },
            Expr::Binary("&&", l, r) => Value::Bool(self.truth(l, scope)? && self.truth(r, scope)?),
            Expr::Binary("||", l, r) => Value::Bool(self.truth(l, scope)? || self.truth(r, scope)?),
            Expr::Binary(operator, l, r) => match (*operator, self.value(l, scope)?, self.value(r, scope)?) {
                ("==", Value::Bool(l), Value::Bool(r)) => Value::Bool(l == r),
                ("!=", Value::Bool(l), Value::Bool(r)) => Value::Bool(l != r),
                ("==", Value::Int(l), Value::Int(r)) => Value::Bool(l == r),
                ("!=", Value::Int(l), Value::Int(r)) => Value::Bool(l != r),
                ("<", Value::Int(l), Value::Int(r)) => Value::Bool(l < r),
                (">", Value::Int(l), Value::Int(r)) => Value::Bool(l > r),
                ("<=", Value::Int(l), Value::Int(r)) => Value::Bool(l <= r),
                (">=", Value::Int(l), Value::Int(r)) => Value::Bool(l >= r),
                ("+", Value::Int(l), Value::Int(r)) => Value::Int(l.checked_add(r).ok_or_else(overflow)?),
                ("-", Value::Int(l), Value::Int(r)) => Value::Int(l.checked_sub(r).ok_or_else(overflow)?),
                ("*", Value::Int(l), Value::Int(r)) => Value::Int(l.checked_mul(r).ok_or_else(overflow)?),
                _ => return Err(format!("{expr} has operands of the wrong type")),
            },
        })
    }
}

/// The result, and the names of every function that ran.
fn self_check(module: &Module) -> Result<(bool, BTreeSet<&str>)> {
    let mut run = Run { module, called: BTreeSet::new(), calls: 0, depth: 0 };
    let passed = run.call("self_check", &[])? == Value::Bool(true);
    Ok((passed, run.called))
}

/* ---- Taking clauses out ---- */

/// Takes out the clause `*skip` places ahead, and returns what it was. Without its
/// clause, `a && b` is `a`.
fn take_clause(expr: &mut Expr, skip: &mut usize) -> Option<String> {
    match expr {
        Expr::Binary(operator @ ("&&" | "||"), l, r) => {
            for side in [l, r] {
                let same = matches!(side.as_ref(), Expr::Binary(inner, ..) if inner == operator);
                if !same {
                    if *skip == 0 {
                        let clause = side.to_string();
                        **side = Expr::Literal(Value::Bool(*operator == "&&"));
                        return Some(clause);
                    }
                    *skip -= 1;
                }
                if let Some(clause) = take_clause(side, skip) {
                    return Some(clause);
                }
            }
            None
        }
        Expr::Binary(_, l, r) => take_clause(l, skip).or_else(|| take_clause(r, skip)),
        Expr::Unary(_, e) => take_clause(e, skip),
        Expr::Call(_, arguments) => arguments.iter_mut().find_map(|a| take_clause(a, skip)),
        Expr::Literal(_) | Expr::Name(_) => None,
    }
}

fn take_clause_in(body: &mut [Statement], skip: &mut usize) -> Option<String> {
    body.iter_mut().find_map(|statement| match statement {
        Statement::Return(value) => take_clause(value, skip),
        Statement::If(condition, inner) => {
            if *skip == 0 {
                let guard = format!("if {condition}");
                *condition = Expr::Literal(Value::Bool(false));
                return Some(guard);
            }
            *skip -= 1;
            take_clause(condition, skip).or_else(|| take_clause_in(inner, skip))
        }
    })
}

type Checked<T> = std::result::Result<T, Vec<String>>;

/// How many clauses the rules have, or what is wrong.
fn check_module(text: &str) -> Checked<usize> {
    let module = parse(text).map_err(|e| vec![e])?;
    check_types(&module).map_err(|e| vec![e])?;
    let (passed, called) = self_check(&module).map_err(|e| vec![e])?;
    if !passed {
        return Err(vec!["self_check() is false".into()]);
    }
    let mut clauses = 0;
    let uncalled = module.keys().filter(|name| !called.contains(name.as_str()));
    let mut problems: Vec<String> =
        uncalled.map(|name| format!("self_check() never calls {name}")).collect();
    for name in module.keys().filter(|name| *name != "self_check") {
        for index in 0.. {
            let mut weaker = module.clone();
            let body = &mut weaker.get_mut(name).expect("the name is from this module").body;
            let Some(clause) = take_clause_in(body, &mut { index }) else {
                break;
            };
            clauses += 1;
            if self_check(&weaker).is_ok_and(|(passed, _)| passed) {
                problems.push(format!("self_check() still passes when {name} loses {clause}"));
            }
        }
    }
    if problems.is_empty() { Ok(clauses) } else { Err(problems) }
}

fn rule_sources() -> Result<Vec<String>> {
    let output = Command::new("git")
        .args(["ls-files", "-z", "--cached", "--", "src", "formal"])
        .output()
        .map_err(|e| format!("cannot list tracked Git sources: {e}"))?;
    if !output.status.success() {
        return Err("git ls-files failed; no trusted checkout".into());
    }
    let list = String::from_utf8(output.stdout).map_err(|_| "a tracked path is not UTF-8")?;
    let sources: Vec<String> =
        list.split('\0').filter(|p| p.ends_with(".atto")).map(str::to_owned).collect();
    if sources.is_empty() { Err("no tracked .atto sources".into()) } else { Ok(sources) }
}

fn read(path: &str) -> Result<String> {
    let size = fs::metadata(path).map_err(|e| format!("cannot read: {e}"))?.len();
    if size > MAX_SOURCE_BYTES {
        return Err("the source is too big".into());
    }
    fs::read_to_string(path).map_err(|e| format!("cannot read: {e}"))
}

/// The report, or every problem. `files` has the path and the text of each source.
fn check_all(files: &[(String, String)], except: &[String]) -> Checked<Vec<String>> {
    let (mut report, mut problems) = (Vec::new(), Vec::new());
    for path in except.iter().filter(|e| !files.iter().any(|(path, _)| path == *e)) {
        problems.push(format!("{path}: is excepted but is not a tracked source"));
    }
    let mut checked = 0;
    for (path, text) in files {
        if except.contains(path) {
            match parse(text) {
                Ok(module) if module.contains_key("self_check") => {
                    problems.push(format!("{path}: does not need its exception"));
                }
                Ok(_) => report.push(format!("{path}: EXCEPTED, has no self_check")),
                Err(why) => report.push(format!("{path}: EXCEPTED, cannot be read: {why}")),
            }
        } else {
            match check_module(text) {
                Ok(clauses) => {
                    checked += 1;
                    report.push(format!("{path}: true, and it notices each of {clauses} missing clauses"));
                }
                Err(found) => problems.extend(found.iter().map(|p| format!("{path}: {p}"))),
            }
        }
    }
    if checked == 0 {
        problems.push("no module has a self_check that can run".into());
    }
    if !problems.is_empty() {
        return Err(problems);
    }
    report.push(format!(
        "ATTOXP_ATTO_SELF_CHECK_PASS modules={checked} excepted={}",
        except.len()
    ));
    Ok(report)
}

fn run(except: &[String]) -> Checked<Vec<String>> {
    let sources = rule_sources().map_err(|e| vec![e])?;
    let files: Result<Vec<(String, String)>> = sources
        .into_iter()
        .map(|path| read(&path).map(|text| (path.clone(), text)).map_err(|e| format!("{path}: {e}")))
        .collect();
    check_all(&files.map_err(|e| vec![e])?, except)
}

/// The paths after `--all`, each with `--except` before it.
fn exceptions(arguments: &[String]) -> Option<Vec<String>> {
    let (first, rest) = arguments.split_first()?;
    let pairs = rest.chunks(2).map(|pair| match pair {
        [flag, path] if flag == "--except" => Some(path.clone()),
        _ => None,
    });
    if first == "--all" { pairs.collect() } else { None }
}

fn main() -> ExitCode {
    let arguments: Vec<String> = env::args().skip(1).collect();
    let Some(except) = exceptions(&arguments) else {
        eprintln!("usage: atto_self_check --all [--except <path>]...");
        return ExitCode::FAILURE;
    };
    match run(&except) {
        Ok(report) => {
            report.iter().for_each(|line| println!("{line}"));
            ExitCode::SUCCESS
        }
        Err(problems) => {
            problems.iter().for_each(|line| eprintln!("atto_self_check: {line}"));
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn with_check(rules: &str, check: &str) -> String {
        format!("// Rules.\ndefine module m as\n{rules}\npub fnc self_check(): bool {{ return {check}; }}\nend\n")
    }

    fn is_true(expression: &str) -> bool {
        self_check(&parse(&with_check("", expression)).unwrap()).unwrap().0
    }

    fn denies(text: &str, why: &str) {
        let problems = check_module(text).expect_err(text);
        assert!(problems.iter().any(|p| p.contains(why)), "{problems:?}");
    }

    const GATE: &str = "pub fnc gate(bool open, int pins): bool { return open && pins == 0; }";

    #[test]
    fn admits_a_rule_whose_clauses_are_all_checked() {
        let text = with_check(GATE, "gate(true, 0) && !gate(false, 0) && !gate(true, 1)");
        assert_eq!(check_module(&text), Ok(2));
    }

    #[test]
    fn denies_a_false_self_check() {
        denies(&with_check(GATE, "gate(true, 1)"), "self_check() is false");
    }

    #[test]
    fn denies_a_clause_that_nothing_checks() {
        denies(&with_check(GATE, "gate(true, 0) && !gate(false, 0)"), "gate loses (pins == 0)");
        denies(&with_check(GATE, "40 + 2 == 42"), "gate loses open");
        let either = "fnc either(bool a, bool b): bool { return a || b; }";
        denies(&with_check(either, "either(true, false) && !either(false, false)"), "either loses b");
    }

    #[test]
    fn finds_clauses_in_conditions_and_nested_groups() {
        let rules = "fnc f(bool a, bool b, bool c): bool {
            if a && (b || c); then return true; fi
            if (b && c) { return true; } fi
            return false; }";
        let module = parse(&with_check(rules, "true")).unwrap();
        let taken = |index| take_clause_in(&mut module["f"].body.clone(), &mut { index });
        let all: Vec<String> = (0..).map_while(taken).collect();
        assert_eq!(all, ["if (a && (b || c))", "a", "(b || c)", "b", "c", "if (b && c)", "b", "c"]);
    }

    fn all(files: &[(&str, &str)], except: &[&str]) -> Checked<Vec<String>> {
        let files: Vec<_> = files.iter().map(|(p, t)| (p.to_string(), t.to_string())).collect();
        check_all(&files, &except.iter().map(|e| e.to_string()).collect::<Vec<_>>())
    }

    #[test]
    fn lists_what_it_does_not_run() {
        let good = with_check("", "true");
        let odd = with_check("fnc f(): String { return 1; }", "true");
        let none = "define module m as\npub fnc x(): int { return 1; }\nend\n";
        let files = [("a", good.as_str()), ("b", none), ("c", odd.as_str())];
        let report = all(&files, &["b", "c"]).unwrap().join("\n");
        assert!(report.contains("b: EXCEPTED, has no self_check"), "{report}");
        assert!(report.contains("c: EXCEPTED, cannot be read: line 3"), "{report}");
        assert!(report.ends_with("PASS modules=1 excepted=2"), "{report}");
    }

    #[test]
    fn denies_a_file_without_a_self_check() {
        let good = with_check("", "true");
        let renamed = good.replace("self_check", "self_checks");
        let spaced = with_check("", "false").replace("self_check()", "self_check ()");
        let files = [("a", good.as_str()), ("b", renamed.as_str()), ("c", spaced.as_str())];
        assert_eq!(all(&files, &[]).unwrap_err(), ["b: self_check is not defined", "c: self_check() is false"]);
        assert_eq!(all(&[("a", "pub fnc x(): int { return 1; }")], &[]).unwrap_err().len(), 2);
    }

    #[test]
    fn denies_an_exception_that_is_not_needed() {
        let good = with_check("", "true");
        let files = [("a", good.as_str()), ("b", good.as_str())];
        assert_eq!(all(&files, &["b"]).unwrap_err(), ["b: does not need its exception"]);
        assert_eq!(all(&files, &["z"]).unwrap_err(), ["z: is excepted but is not a tracked source"]);
        assert_eq!(all(&[], &[]).unwrap_err(), ["no module has a self_check that can run"]);
    }

    #[test]
    fn reads_its_arguments() {
        let read = |text: &str| exceptions(&text.split(' ').map(str::to_owned).collect::<Vec<_>>());
        assert_eq!(read("--all"), Some(vec![]));
        assert_eq!(read("--all --except a --except b"), Some(vec!["a".into(), "b".into()]));
        for wrong in ["", "--none", "--all a", "--all --except", "--all a --except"] {
            assert_eq!(read(wrong), None, "{wrong}");
        }
    }

    #[test]
    fn follows_precedence() {
        for expression in [
            "1 + 2 * 3 == 7", "(1 + 2) * 3 == 9", "10 - 3 - 2 == 5", "true || false && false",
            "!(true && false)", "!false == true", "1 < 2 == true", "-1 < 0", "2 - -1 == 3", "3 >= 3 && 3 <= 3 && 3 != 4",
        ] {
            assert!(is_true(expression), "{expression}");
        }
        assert!(!is_true("false && true || false"));
    }

    #[test]
    fn stops_at_the_first_answer() {
        assert!(is_true("true || missing()"));
        assert!(!is_true("false && missing()"));
    }

    #[test]
    fn both_forms_of_if_return_early() {
        let rules = "fnc sign(int n): int { if n < 0; then return -1; fi if (n == 0) { return 0; } fi return 1; }";
        let text = with_check(rules, "sign(-5) == -1 && sign(0) == 0 && sign(5) == 1");
        assert_eq!(check_module(&text), Ok(2));
        denies(&with_check(rules, "sign(5) == 1 && sign(0) == 0"), "sign loses if (n < 0)");
    }

    #[test]
    fn denies_a_rule_that_is_never_called() {
        let rules = format!("{GATE}\nfnc same(int n): int {{ return n; }}");
        let check = "gate(true, 0) && !gate(false, 0) && !gate(true, 1)";
        denies(&with_check(&rules, check), "self_check() never calls same");
        denies(&with_check(&rules, &format!("{check} || same(1) == 1")), "never calls same");
        assert!(check_module(&with_check(&rules, &format!("{check} && same(1) == 1"))).is_ok());
    }

    #[test]
    fn checks_code_that_does_not_run() {
        denies(&with_check("", "true || missing()"), "self_check: missing is not defined");
        let rules = "fnc f(int a): bool { if a < 0; then return missing(b); fi return true; }";
        denies(&with_check(rules, "f(1)"), "f: missing is not defined");
        let rules = "fnc f(int a): bool { if a < 0; then return a; fi return true; }";
        denies(&with_check(rules, "f(1)"), "f: a has type int and not bool");
    }

    #[test]
    fn denies_what_it_cannot_run() {
        for (expression, why) in [
            ("missing()", "missing is not defined"),
            ("x", "x is not defined"),
            ("1", "1 has type int and not bool"),
            ("1 && true", "1 has type int and not bool"),
            ("true + 1 == 2", "true has type bool and not int"),
            ("true == 1", "1 has type int and not bool"),
            ("-true == 1", "true has type bool and not int"),
            ("gate(true)", "wrong number of arguments"),
            ("gate(1, true)", "1 has type int and not bool"),
            ("9223372036854775807 + 1 > 0", "overflows"),
            ("9223372036854775808 > 0", "expected a 64-bit number"),
            ("self_check()", "too many calls"),
            ("\"text\" == 1", "unsupported character"),
            ("7 / 2 == 3", "unsupported character"),
        ] {
            denies(&with_check(GATE, expression), why);
        }
    }

    #[test]
    fn denies_other_syntax() {
        for (rules, why) in [
            ("fnc f(): int { let int x = 1; return x; }", "expected return or if, found let"),
            ("fnc f(): String { return 1; }", "expected int or bool, found String"),
            ("fnc f(bool a): bool { if a; then return true; else return false; fi }", "found else"),
            ("fnc f(): bool { }\nfnc f(): bool { }", "f is defined twice"),
            ("fnc f(int a, int a): int { return a; }", "the parameter a is defined twice"),
        ] {
            denies(&with_check(rules, "true"), why);
        }
        denies("define module m as\nend\n", "self_check is not defined");
        denies("define module m as\nend\nend\n", "line 3: expected the end of the file");
        denies("", "line 1: expected define, found the end of the file");
        denies(&with_check("", &"(".repeat(100_000)), "less nesting");
    }

    #[test]
    fn denies_a_path_without_a_return() {
        let rules = "fnc f(bool a): bool { if a; then return true; fi }";
        denies(&with_check(rules, "f(true) && !f(false)"), "f does not end with a return");
    }
}
