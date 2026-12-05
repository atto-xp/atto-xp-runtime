//! Production negative-control mutation generator, implemented in Rust.
//! It rewrites exactly one reviewed anchor, refusing source drift or
//! ambiguous matches before the C refinement/TLC negative control executes.
use std::env;
use std::fs;
use std::path::Path;
use std::process::ExitCode;

fn replace_once(src: &str, anchor: &str, mutation: &str) -> Result<String, String> {
    if src.matches(anchor).count() != 1 {
        return Err(format!("mutation anchor count != 1: {anchor:?}"));
    }
    Ok(src.replacen(anchor, mutation, 1))
}

fn make_mutant(kind: &str, src: &str) -> Result<String, String> {
    match kind {
        "native" => replace_once(
            src,
            "    e->live=0;\n    e->revoked=1;",
            "    e->live=1;\n    e->revoked=1;",
        ),
        "generation" => replace_once(
            src, "if (a->next_press_generation == UINT64_MAX)", "if (0)",
        ),
        "tlc" => {
            let renamed = replace_once(
                src,
                "MODULE HandleLifecycle",
                "MODULE HandleLifecycleMutant",
            )?;
            replace_once(&renamed, "  /\\ pins > 0", "  /\\ pins >= 0")
        }
        _ => Err(format!("unknown mutation target: {kind}")),
    }
}

fn execute(kind: &str, path: &Path) -> Result<(), String> {
    let source = match kind {
        "native" => "native/attoxp_handle_table.c",
        "tlc" => "formal/HandleLifecycle.tla",
        "generation" => "native/attoxp_app.c",
        _ => return Err(format!("unknown mutation target: {kind}")),
    };
    let raw = fs::read_to_string(source).map_err(|e| format!("{source}: {e}"))?;
    let generated = make_mutant(kind, &raw)?;
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    fs::write(path, generated).map_err(|e| format!("{}: {e}", path.display()))
}

fn main() -> ExitCode {
    let args = env::args().skip(1).collect::<Vec<_>>();
    if args.len() != 2 {
        eprintln!("usage: negative_mutants native|tlc|generation OUTPUT_PATH");
        return ExitCode::FAILURE;
    }
    match execute(&args[0], Path::new(&args[1])) {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("ATTOXP_MUTANT_DENIED {error}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn native_mutation_changes_only_revoke_flag() {
        let src = "before\n    e->live=0;\n    e->revoked=1;\nafter\n";
        assert_eq!(
            make_mutant("native", src).unwrap(),
            "before\n    e->live=1;\n    e->revoked=1;\nafter\n"
        );
    }

    #[test]
    fn tlc_mutation_changes_only_pins_guard_and_module_name() {
        let src = "---- MODULE HandleLifecycle ----\n  /\\ pins > 0\n";
        assert_eq!(
            make_mutant("tlc", src).unwrap(),
            "---- MODULE HandleLifecycleMutant ----\n  /\\ pins >= 0\n"
        );
    }

    #[test]
    fn refuses_missing_or_ambiguous_native_anchor() {
        assert!(make_mutant("native", "not the production code").is_err());
        let one = "    e->live=0;\n    e->revoked=1;";
        assert!(make_mutant("native", &format!("{one}\n{one}\n")).is_err());
    }

    #[test]
    fn refuses_missing_or_ambiguous_tlc_anchor() {
        assert!(make_mutant("tlc", "MODULE HandleLifecycle\nno pins").is_err());
        let duplicated = "MODULE HandleLifecycle\nMODULE HandleLifecycle\n  /\\ pins > 0";
        assert!(make_mutant("tlc", duplicated).is_err());
        let guards = "MODULE HandleLifecycle\n  /\\ pins > 0\n  /\\ pins > 0";
        assert!(make_mutant("tlc", guards).is_err());
    }

    #[test]
    fn generation_changes_exactly_one_guard() {
        let guard = "if (a->next_press_generation == UINT64_MAX)";
        assert_eq!(make_mutant("generation", &format!("before {guard} after")).unwrap(),
            "before if (0) after");
        assert!(make_mutant("generation", "").is_err());
        assert!(make_mutant("generation", &format!("{guard} {guard}")).is_err());
    }

    #[test]
    fn does_not_allow_unknown_mutation_target() {
        assert!(make_mutant("unknown", "x").is_err());
    }
}
