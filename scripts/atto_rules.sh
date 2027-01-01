#!/usr/bin/env bash
# Compiles rules/*.atto to the C in include/atto.
#   scripts/atto_rules.sh check   fail if the checked-in files differ
#   scripts/atto_rules.sh write   replace the checked-in files
# ATTOC_C_SOURCE and ATTOC_SOURCE are clean checkouts of atto-source.c and
# atto-source.rs at the commits below, each built with `cargo build --locked`.
set -euo pipefail
ATTOC_C_COMMIT=f53ca06958b131ede4478ad45a55976ce7b42270
ATTOC_COMMIT=69b60fc4216a127f4344f815c36c336ba85038d2

mode="${1:-}"
case "$mode" in check|write) ;; *) echo "usage: $0 check|write" >&2; exit 2 ;; esac
cd "$(dirname "$0")/.."

require_commit() {
  local actual
  actual="$(git -C "$1" rev-parse HEAD)"
  if test "$actual" != "$2"; then
    echo "$1 is at $actual, expected $2" >&2
    exit 1
  fi
}
require_commit "${ATTOC_C_SOURCE:?}" "$ATTOC_C_COMMIT"
require_commit "${ATTOC_SOURCE:?}" "$ATTOC_COMMIT"

out="$(mktemp -d)"
trap 'rm -rf -- "$out"' EXIT
cp "$ATTOC_C_SOURCE/runtime/atto_rt.h" "$out/atto_rt.h"
for source in rules/*.atto; do
  name="$(basename "$source" .atto)"
  "$ATTOC_SOURCE/target/debug/attoc" --emit-header=c --unit "attoxp/$name" "$source" >"$out/$name.atto.h"
  "$ATTOC_C_SOURCE/target/debug/attoc-c" --emit=c-library --unit "attoxp/$name" \
    --header "$name.atto.h" "$source" -o "$out/$name.c"
done

if test "$mode" = write; then
  mkdir -p include/atto
  cp "$out"/* include/atto/
  echo "ATTO_RULES_WRITTEN"
else
  diff -ru "$out" include/atto
  echo "ATTO_RULES_MATCH_SOURCE=PASS"
fi
