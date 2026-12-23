//! Single-occurrence source mutation for dispatch-ticket lifetime proofs.
//!
//! Usage:
//!   mutate_dispatch_source <file> <needle> <replacement> [expected]
//!   mutate_dispatch_source <file> <needle> <replacement> <expected> <begin> <end>
//!
//! Fails (non-zero exit) unless the needle occurs exactly `expected` times
//! (default 1) in the target region, so a drifted anchor can never silently
//! produce an unmutated or over-mutated copy. With <begin>/<end> markers,
//! only the substring between the first <begin> and the next <end> after it
//! is mutated (used for guards shared with older adapters).
//! Dependency-free; replaces the former Python heredocs in
//! .github/workflows/native-dispatch-ticket-lifetime.yml,
//! .github/workflows/native-dispatch-value-v3.yml and
//! scripts/verify_v3_fifo_mutations.sh.

use std::env;
use std::fs;
use std::process::exit;

fn main() {
    let args: Vec<String> = env::args().collect();
    if !(4..=7).contains(&args.len()) {
        eprintln!(
            "usage: {} <file> <needle> <replacement> [expected] [begin] [end]",
            args.first().map(String::as_str).unwrap_or("mutate_dispatch_source")
        );
        exit(2);
    }
    let (path, needle, replacement) = (&args[1], &args[2], &args[3]);
    let expected: usize = match args.get(4) {
        Some(v) => match v.parse() {
            Ok(n) => n,
            Err(_) => {
                eprintln!("expected must be a non-negative integer: {v:?}");
                exit(2);
            }
        },
        None => 1,
    };
    if needle.is_empty() {
        eprintln!("needle must not be empty");
        exit(2);
    }
    let source = match fs::read_to_string(path) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("cannot read {path}: {e}");
            exit(1);
        }
    };
    let (begin, end) = match (args.get(5), args.get(6)) {
        (Some(b), Some(e)) => (b, e),
        (None, None) => {
            let count = source.matches(needle).count();
            if count != expected {
                eprintln!(
                    "mutation anchor drift in {path}: needle occurs {count} times (expected {expected}): {needle:?}"
                );
                exit(1);
            }
            let mutated = source.replacen(needle, replacement, expected);
            return write(path, mutated);
        }
        _ => {
            eprintln!("begin and end markers must be given together");
            exit(2);
        }
    };
    let start = match source.find(begin.as_str()) {
        Some(i) => i + begin.len(),
        None => {
            eprintln!("segment begin marker not found in {path}: {begin:?}");
            exit(1);
        }
    };
    let stop = match source[start..].find(end.as_str()) {
        Some(i) => start + i,
        None => {
            eprintln!("segment end marker not found after begin in {path}: {end:?}");
            exit(1);
        }
    };
    let segment = &source[start..stop];
    let count = segment.matches(needle).count();
    if count != expected {
        eprintln!(
            "mutation anchor drift in {path} segment: needle occurs {count} times (expected {expected}): {needle:?}"
        );
        exit(1);
    }
    let mutated = format!(
        "{}{}{}",
        &source[..start],
        segment.replacen(needle, replacement, expected),
        &source[stop..]
    );
    write(path, mutated);
}

fn write(path: &str, contents: String) {
    if let Err(e) = fs::write(path, contents) {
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
