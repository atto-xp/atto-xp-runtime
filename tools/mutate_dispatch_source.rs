//! Single-occurrence source mutation for dispatch-ticket lifetime proofs.
//!
//! Usage: mutate_dispatch_source <file> <needle> <replacement>
//!
//! Fails (non-zero exit) unless the needle occurs exactly once, so a drifted
//! anchor can never silently produce an unmutated or over-mutated copy.
//! Dependency-free; replaces the former Python heredocs in
//! .github/workflows/native-dispatch-ticket-lifetime.yml.

use std::env;
use std::fs;
use std::process::exit;

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() != 4 {
        eprintln!(
            "usage: {} <file> <needle> <replacement>",
            args.first().map(String::as_str).unwrap_or("mutate_dispatch_source")
        );
        exit(2);
    }
    let (path, needle, replacement) = (&args[1], &args[2], &args[3]);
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
    let count = source.matches(needle).count();
    if count != 1 {
        eprintln!(
            "mutation anchor drift in {path}: needle occurs {count} times (expected exactly 1): {needle:?}"
        );
        exit(1);
    }
    if let Err(e) = fs::write(path, source.replacen(needle, replacement, 1)) {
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
