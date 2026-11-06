#!/usr/bin/env bash
set -euo pipefail
: "${TLA_TOOLS_JAR:?TLA_TOOLS_JAR must point to a verified, pinned tla2tools.jar}"
test -f "$TLA_TOOLS_JAR"
jar="$(cd "$(dirname "$TLA_TOOLS_JAR")" && pwd)/$(basename "$TLA_TOOLS_JAR")"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd formal
timeout 90s java -cp "$jar" tlc2.TLC -workers 1 -config SceneLifecycle.cfg SceneLifecycle.tla >"$work/safe.log" 2>&1 || {
  cat "$work/safe.log"
  exit 1
}
grep -q "Model checking completed. No error has been found" "$work/safe.log" || {
  cat "$work/safe.log"
  echo "TLC gave no positive proof result" >&2
  exit 1
}
if timeout 90s java -cp "$jar" tlc2.TLC -workers 1 -config SceneLifecycle.cfg SceneLifecycleMutant.tla >"$work/mutant.log" 2>&1; then
  cat "$work/mutant.log"
  echo "Mutant unexpectedly passed TLC" >&2
  exit 1
fi
grep -Eq "Invariant NoZombie is violated" "$work/mutant.log" || {
  cat "$work/mutant.log"
  echo "Mutant did not yield the expected invariant counterexample" >&2
  exit 1
}
echo "TLC PASS: bounded scene lifecycle safety; resurrection mutant rejected"
