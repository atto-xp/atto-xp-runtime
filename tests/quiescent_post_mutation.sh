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
set +e
(ulimit -c 0; timeout 30s .build/mutant_app_test) > .build/mutant_app_test.log 2>&1
rc=$?
set -e
if [[ "$rc" -eq 0 || "$rc" -eq 124 || "$rc" -eq 125 ]]; then
  echo "FAIL: the native destroy-wait mutant was not conclusively rejected (exit=$rc)" >&2
  cat .build/mutant_app_test.log >&2
  exit 1
fi
if ! grep -Fq 'ATTOXP_POST_QUIESCENCE_VIOLATION' .build/mutant_app_test.log; then
  echo "FAIL: mutant failed without the expected quiescence counterexample" >&2
  cat .build/mutant_app_test.log >&2
  exit 1
fi
echo 'ATTOXP_POST_QUIESCENCE_MUTANT_DETECTED=PASS'
