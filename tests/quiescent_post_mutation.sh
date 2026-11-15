#!/usr/bin/env bash
# Source mutation against the REAL native runtime's destroy wait.
# Test is expected to fail with a named counterexample; never treat a timeout,
# unrelated compiler failure, or sanitizer startup failure as a valid witness.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .build
python3 - <<'PY'
from pathlib import Path
src=Path('native/attoxp_app.c').read_text()
needle='  while (a->inflight_posts != 0) axp_cond_wait(&a->posts_idle, &a->queue_mu);'
assert src.count(needle) == 1, 'production wait anchor is missing/ambiguous'
Path('.build/mutant_app.c').write_text(src.replace(
    needle, '  /* MUTANT: quiescence wait intentionally removed */', 1))
PY
${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic -UNDEBUG \
  -Iinclude -Ivendor/attoxp/atto-xp-abi/include -pthread \
  native/attoxp_handle_table.c .build/mutant_app.c native/attoxp_smoke.c \
  vendor/attoxp/atto-xp-abi/native/attoxp_wire.c tests/app_test.c \
  -o .build/mutant_app_test
python3 - <<'PY'
from pathlib import Path
import resource
import subprocess
import sys

def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

try:
    proc = subprocess.run(['.build/mutant_app_test'], stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, timeout=30,
                          preexec_fn=no_core)
except subprocess.TimeoutExpired:
    sys.exit('FAIL: source mutant did not finish within 30 seconds')

log = proc.stdout
Path('.build/mutant_app_test.log').write_text(log)
if proc.returncode == 0:
    sys.exit('FAIL: unsafe native destroy-wait mutant returned success')
if 'ATTOXP_POST_QUIESCENCE_VIOLATION' not in log:
    sys.stderr.write(log)
    sys.exit('FAIL: mutant failed without its named runtime counterexample')
print('ATTOXP_POST_QUIESCENCE_MUTANT_DETECTED=PASS')
PY
