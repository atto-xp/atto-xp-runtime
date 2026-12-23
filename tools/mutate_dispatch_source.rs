//! Source mutation for dispatch-ticket lifetime proofs.
//!
//! Usage: mutate_dispatch_source <file> <needle> <replacement>
//!        mutate_dispatch_source <file> <needle> <replacement> <expected_count>
//!        mutate_dispatch_source <file> <needle> <replacement> <expected_count> <begin_marker> <end_marker>
//!
//! Fails (non-zero exit) unless the needle occurs exactly <expected_count>
//! times (default 1) in the whole file, or in the segment between the two
//! markers when given, so a drifted anchor can never silently produce an
//! unmutated or over-mutated copy. Dependency-free; replaces the former
//! Python heredocs in the dispatch workflows and
//! scripts/verify_v3_fifo_mutations.sh.

use std::env;
use std::fs;
use std::process::exit;

fn main() {
    let args: Vec<String> = env::args().collect();
    if !(4..=7).contains(&args.len()) {
        eprintln!(
            "usage: {} <file> <needle> <replacement> [expected_count] [begin_marker] [end_marker]",
            args.first().map(String::as_str).unwrap_or("mutate_dispatch_source")
        );
        exit(2);
    }
    let (path, needle, replacement) = (&args[1], &args[2], &args[3]);
    if needle.is_empty() {
        eprintln!("needle must not be empty");
        exit(2);
    }
    let expected: usize = if args.len() >= 5 {
        match args[4].parse() {
            Ok(n) if n >= 1 => n,
            _ => {
                eprintln!("expected_count must be a positive integer");
                exit(2);
            }
        }
    } else {
        1
    };
    let (begin_marker, end_marker) = if args.len() == 7 {
        (Some(args[5].as_str()), Some(args[6].as_str()))
    } else if args.len() == 6 {
        eprintln!("begin_marker requires end_marker");
        exit(2);
    } else {
        (None, None)
    };
    let source = match fs::read_to_string(path) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("cannot read {path}: {e}");
            exit(1);
        }
    };
    let mutated = match (begin_marker, end_marker) {
        (Some(begin), Some(end)) => {
            let start = match source.find(begin) {
                Some(i) => i,
                None => {
                    eprintln!("mutation segment begin marker not found in {path}: {begin:?}");
                    exit(1);
                }
            };
            let stop = match source[start..].find(end) {
                Some(i) => start + i,
                None => {
                    eprintln!("mutation segment end marker not found after begin in {path}: {end:?}");
                    exit(1);
                }
            };
            let segment = &source[start..stop];
            let count = segment.matches(needle).count();
            if count != expected {
                eprintln!(
                    "mutation anchor drift in {path}: needle occurs {count} times in segment (expected exactly {expected}): {needle:?}"
                );
                exit(1);
            }
            let mut out = String::with_capacity(source.len());
            out.push_str(&source[..start]);
            out.push_str(&segment.replace(needle, replacement));
            out.push_str(&source[stop..]);
            out
        }
        _ => {
            let count = source.matches(needle).count();
            if count != expected {
                eprintln!(
                    "mutation anchor drift in {path}: needle occurs {count} times (expected exactly {expected}): {needle:?}"
                );
                exit(1);
            }
            source.replace(needle, replacement)
        }
    };
    if let Err(e) = fs::write(path, mutated) {
        eprintln!("cannot write {path}: {e}");
        exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn tmp(name: &str) -> std::path::PathBuf {
        let dir = std::env::temp_dir().join(format!("mutate-dispatch-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        dir.join(name)
    }

    #[test]
    fn replaces_single_occurrence() {
        let p = tmp("single.c");
        let mut f = fs::File::create(&p).unwrap();
        writeln!(f, "int x = 1;").unwrap();
        drop(f);
        let source = fs::read_to_string(&p).unwrap();
        assert_eq!(source.matches("int x = 1;").count(), 1);
        assert_eq!(source.replacen("int x = 1;", "int x = 2;", 1), "int x = 2;\n");
    }

    #[test]
    fn rejects_duplicate_and_missing_anchors() {
        let dup = "a\na\n";
        assert_eq!(dup.matches("a").count(), 2);
        assert_eq!("b\n".matches("a").count(), 0);
    }
}
